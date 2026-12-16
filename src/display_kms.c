/* KMS-backend: dumb buffers, legacy modeset och page flip med händelser. */
#include "display_priv.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <drm_fourcc.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

struct kms {
	struct pk_display base;
	uint32_t conn_id, crtc_id;
	drmModeModeInfo mode;
	drmModeCrtc *saved;
	uint32_t handle[2], fb_id[2];
	size_t size[2];
	bool master;
	uint32_t dpms; /* connectorns DPMS-property, 0 = ingen: stäng av CRTC:n i stället */
};

static void on_page_flip(int fd, unsigned seq, unsigned sec, unsigned usec, void *data)
{
	(void)fd;
	(void)seq;
	pk_display_flip_done(data, (uint64_t)sec * 1000000 + usec);
}

static int kms_dispatch(struct pk_display *d)
{
	drmEventContext ev = { .version = 2, .page_flip_handler = on_page_flip };
	return drmHandleEvent(d->fd, &ev);
}

static int kms_flip(struct pk_display *d)
{
	struct kms *k = (struct kms *)d;
	int back = d->front ^ 1;
	if (drmModePageFlip(d->fd, k->crtc_id, k->fb_id[back], DRM_MODE_PAGE_FLIP_EVENT, d)) {
		fprintf(stderr, "pekskal: page flip: %s\n", strerror(errno));
		return -1;
	}
	d->pending = true;
	return 0;
}

static int kms_set_power(struct pk_display *d, bool on)
{
	struct kms *k = (struct kms *)d;
	int r = k->dpms ? drmModeConnectorSetProperty(d->fd, k->conn_id, k->dpms, on ? DRM_MODE_DPMS_ON : DRM_MODE_DPMS_OFF)
		: on ? drmModeSetCrtc(d->fd, k->crtc_id, k->fb_id[d->front], 0, 0, &k->conn_id, 1, &k->mode)
		     : drmModeSetCrtc(d->fd, k->crtc_id, 0, 0, 0, NULL, 0, NULL);
	if (r)
		fprintf(stderr, "pekskal: skärmen %s: %s\n", on ? "på" : "av", strerror(errno));
	return r ? -1 : 0;
}

/* Connectorns property med namnet name, 0 om den saknas. */
static uint32_t find_prop(int fd, uint32_t conn_id, const char *name)
{
	drmModeObjectProperties *props = drmModeObjectGetProperties(fd, conn_id, DRM_MODE_OBJECT_CONNECTOR);
	uint32_t id = 0;
	for (uint32_t i = 0; props && i < props->count_props && !id; i++) {
		drmModePropertyRes *p = drmModeGetProperty(fd, props->props[i]);
		if (p && !strcmp(p->name, name))
			id = p->prop_id;
		drmModeFreeProperty(p);
	}
	drmModeFreeObjectProperties(props);
	return id;
}

static void kms_close(struct pk_display *d)
{
	struct kms *k = (struct kms *)d;
	/* En flip på väg måste landa innan buffertarna försvinner. */
	struct pollfd p = { .fd = d->fd, .events = POLLIN };
	while (d->pending && poll(&p, 1, 200) > 0)
		kms_dispatch(d);
	/* Den som tar över skärmen efter oss ska få den tänd. */
	if (d->off && !kms_set_power(d, true))
		d->off = false;
	if (k->saved) {
		/* Var CRTC:n av när vi kom, stäng av den igen: inga connectorer, inget mode. */
		drmModeCrtc *c = k->saved;
		int r = c->mode_valid ? drmModeSetCrtc(d->fd, c->crtc_id, c->buffer_id, c->x, c->y,
						       &k->conn_id, 1, &c->mode)
				      : drmModeSetCrtc(d->fd, c->crtc_id, 0, 0, 0, NULL, 0, NULL);
		if (r)
			fprintf(stderr, "pekskal: återställ crtc %u: %s\n", c->crtc_id, strerror(errno));
		drmModeFreeCrtc(c);
	}
	for (int i = 0; i < 2; i++) {
		if (d->buf[i].px)
			munmap(d->buf[i].px, k->size[i]);
		if (k->fb_id[i])
			drmModeRmFB(d->fd, k->fb_id[i]);
		if (k->handle[i]) {
			struct drm_mode_destroy_dumb dd = { .handle = k->handle[i] };
			drmIoctl(d->fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
		}
	}
	if (k->master)
		drmDropMaster(d->fd);
	if (d->fd >= 0)
		close(d->fd);
	free(k);
}

static const struct pk_display_ops kms_ops = {
	.flip = kms_flip,
	.dispatch = kms_dispatch,
	.close = kms_close,
	.set_power = kms_set_power,
};

static int find_crtc(int fd, drmModeRes *res, drmModeConnector *conn, uint32_t *crtc_id)
{
	if (conn->encoder_id) {
		drmModeEncoder *enc = drmModeGetEncoder(fd, conn->encoder_id);
		if (enc) {
			*crtc_id = enc->crtc_id;
			drmModeFreeEncoder(enc);
			if (*crtc_id)
				return 0;
		}
	}
	for (int i = 0; i < conn->count_encoders; i++) {
		drmModeEncoder *enc = drmModeGetEncoder(fd, conn->encoders[i]);
		if (!enc)
			continue;
		for (int j = 0; j < res->count_crtcs; j++) {
			if (enc->possible_crtcs & (1u << j)) {
				*crtc_id = res->crtcs[j];
				drmModeFreeEncoder(enc);
				return 0;
			}
		}
		drmModeFreeEncoder(enc);
	}
	return -1;
}

static int create_buffer(struct kms *k, int i)
{
	int fd = k->base.fd;
	struct drm_mode_create_dumb cd = {
		.width = k->mode.hdisplay, .height = k->mode.vdisplay, .bpp = 32,
	};
	if (drmIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd))
		return -1;
	k->handle[i] = cd.handle;
	k->size[i] = cd.size;
	uint32_t handles[4] = { cd.handle }, pitches[4] = { cd.pitch }, offsets[4] = { 0 };
	if (drmModeAddFB2(fd, cd.width, cd.height, DRM_FORMAT_XRGB8888, handles, pitches, offsets,
			  &k->fb_id[i], 0))
		return -1;
	struct drm_mode_map_dumb md = { .handle = cd.handle };
	if (drmIoctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &md))
		return -1;
	void *p = mmap(NULL, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, md.offset);
	if (p == MAP_FAILED)
		return -1;
	k->base.buf[i] = (struct pk_fb){ p, cd.width, cd.height, cd.pitch / 4 };
	memset(p, 0, cd.size);
	return 0;
}

struct pk_display *pk_display_open_kms(const char *card_path)
{
	struct kms *k = calloc(1, sizeof(*k));
	if (!k)
		return NULL;
	struct pk_display *d = &k->base;
	d->ops = &kms_ops;
	d->fd = open(card_path, O_RDWR | O_CLOEXEC);
	if (d->fd < 0) {
		fprintf(stderr, "pekskal: %s: %s\n", card_path, strerror(errno));
		goto fail;
	}
	if (drmSetMaster(d->fd)) {
		fprintf(stderr, "pekskal: drm master: %s (äger lightdm skärmen?)\n", strerror(errno));
		goto fail;
	}
	k->master = true;

	drmModeRes *res = drmModeGetResources(d->fd);
	if (!res) {
		fprintf(stderr, "pekskal: %s är ingen KMS-enhet\n", card_path);
		goto fail;
	}
	drmModeConnector *conn = NULL;
	for (int i = 0; i < res->count_connectors && !conn; i++) {
		conn = drmModeGetConnector(d->fd, res->connectors[i]);
		if (conn && (conn->connection != DRM_MODE_CONNECTED || conn->count_modes == 0)) {
			drmModeFreeConnector(conn);
			conn = NULL;
		}
	}
	if (!conn) {
		fprintf(stderr, "pekskal: ingen ansluten connector\n");
		drmModeFreeResources(res);
		goto fail;
	}
	k->conn_id = conn->connector_id;
	k->mode = conn->modes[0];
	for (int i = 0; i < conn->count_modes; i++) {
		if (conn->modes[i].type & DRM_MODE_TYPE_PREFERRED) {
			k->mode = conn->modes[i];
			break;
		}
	}
	d->w_mm = conn->mmWidth;
	d->h_mm = conn->mmHeight;
	int r = find_crtc(d->fd, res, conn, &k->crtc_id);
	drmModeFreeConnector(conn);
	drmModeFreeResources(res);
	if (r) {
		fprintf(stderr, "pekskal: ingen CRTC till connectorn\n");
		goto fail;
	}
	fprintf(stderr, "pekskal: connector %u crtc %u mode %s %dx%d@%d, %dx%d mm\n", k->conn_id,
		k->crtc_id, k->mode.name, k->mode.hdisplay, k->mode.vdisplay, k->mode.vrefresh,
		d->w_mm, d->h_mm);

	for (int i = 0; i < 2; i++) {
		if (create_buffer(k, i)) {
			fprintf(stderr, "pekskal: dumb buffer: %s\n", strerror(errno));
			goto fail;
		}
	}
	k->dpms = find_prop(d->fd, k->conn_id, "DPMS");
	if (!k->dpms)
		fprintf(stderr, "pekskal: connectorn saknar DPMS, skärmen släcks genom att stänga av CRTC:n\n");
	k->saved = drmModeGetCrtc(d->fd, k->crtc_id);
	if (drmModeSetCrtc(d->fd, k->crtc_id, k->fb_id[0], 0, 0, &k->conn_id, 1, &k->mode)) {
		fprintf(stderr, "pekskal: modeset: %s\n", strerror(errno));
		goto fail;
	}
	return d;
fail:
	kms_close(d);
	return NULL;
}
