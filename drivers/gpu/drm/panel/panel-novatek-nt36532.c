// SPDX-License-Identifier: GPL-2.0-only
/*
 * Novatek NT36532 DSI panels driven over two DSI links
 *
 * The panel takes one stripe of the frame on each link. Commands go to
 * both links at once; the host takes care of that. When each link has a
 * DSI host of its own, the second host is at the end of the panel's port 1
 * and gets a DSI device of its own, which only configures that host.
 */

#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_graph.h>
#include <linux/regulator/consumer.h>

#include <drm/display/drm_dsc.h>
#include <drm/display/drm_dsc_helper.h>
#include <drm/drm_mipi_dsi.h>
#include <drm/drm_modes.h>
#include <drm/drm_panel.h>
#include <drm/drm_probe_helper.h>

struct nt36532_desc {
	const struct drm_display_mode *mode;
	unsigned long hs_rate;
	unsigned long mode_flags;
	void (*init)(struct mipi_dsi_multi_context *ctx);
	/* The host must be up before the panel is prepared. */
	bool prepare_prev_first;
	/* The host leaves the PPS and turning compression on to the panel. */
	bool send_pps;
};

struct nt36532 {
	struct drm_panel panel;
	struct mipi_dsi_device *dsi;
	struct mipi_dsi_device *dsi1;
	const struct nt36532_desc *desc;
	struct regulator *vddi;
	struct regulator *avdd;
	struct regulator *avee;
	struct gpio_desc *reset_gpio;
	struct drm_dsc_config dsc;
};

static inline struct nt36532 *to_nt36532(struct drm_panel *panel)
{
	return container_of(panel, struct nt36532, panel);
}

/* Registers from 0xb0 up are manufacturer commands: generic writes. */
#define nt36532_write(ctx, cmd, seq...)					\
	do {								\
		if ((cmd) < 0xb0)					\
			mipi_dsi_dcs_write_seq_multi(ctx, cmd, seq);	\
		else							\
			mipi_dsi_generic_write_seq_multi(ctx, cmd, seq); \
	} while (0)

#define nt36532_page(ctx, page)						\
	do {								\
		nt36532_write(ctx, 0xff, page);				\
		nt36532_write(ctx, 0xfb, 0x01);				\
	} while (0)

static void tb373fu_tianma_init(struct mipi_dsi_multi_context *ctx)
{
	nt36532_page(ctx, 0x24);
	nt36532_write(ctx, 0x93, 0x1a, 0x00);
	nt36532_write(ctx, 0x94, 0xb8, 0x00);
	nt36532_write(ctx, 0xda, 0x06);
	nt36532_write(ctx, 0x5b, 0x53);
	nt36532_write(ctx, 0xdb, 0x78);
	nt36532_write(ctx, 0xde, 0x09);

	nt36532_page(ctx, 0x20);
	nt36532_write(ctx, 0x58, 0x43);
	nt36532_write(ctx, 0x01, 0x55);
	nt36532_write(ctx, 0x02, 0x55);
	nt36532_write(ctx, 0x08, 0x2d);
	nt36532_write(ctx, 0x65, 0xff);
	nt36532_write(ctx, 0x6d, 0xff);

	nt36532_page(ctx, 0x27);
	nt36532_write(ctx, 0x13, 0x06);
	nt36532_write(ctx, 0xd0, 0x71);
	nt36532_write(ctx, 0xd1, 0x84);
	nt36532_write(ctx, 0xd2, 0x38);
	nt36532_write(ctx, 0xde, 0x43);
	nt36532_write(ctx, 0xdf, 0x02);

	nt36532_page(ctx, 0x20);
	nt36532_write(ctx, 0x0d, 0x43);
	nt36532_write(ctx, 0x69, 0xdd);
	nt36532_write(ctx, 0xff, 0x2a);
	nt36532_write(ctx, 0xb1, 0x00, 0x01);

	nt36532_page(ctx, 0x2a);
	nt36532_write(ctx, 0x1a, 0x1d);

	nt36532_page(ctx, 0x25);
	nt36532_write(ctx, 0x0f, 0x20);
	nt36532_write(ctx, 0x20, 0x53);
	nt36532_write(ctx, 0x27, 0x53);
	nt36532_write(ctx, 0x49, 0x53);
	nt36532_write(ctx, 0x62, 0x53);

	nt36532_page(ctx, 0x26);
	nt36532_write(ctx, 0x52, 0x52);
	nt36532_write(ctx, 0x58, 0x52);
	nt36532_write(ctx, 0x5c, 0x52);
	nt36532_write(ctx, 0x65, 0x52);
	nt36532_write(ctx, 0x73, 0x52);
	nt36532_write(ctx, 0x84, 0x1c, 0x1c, 0x1c);

	nt36532_page(ctx, 0x10);
	nt36532_write(ctx, 0x35, 0x00);
	nt36532_write(ctx, 0x3b, 0x03, 0xb8, 0x1a, 0x0a, 0x0a, 0x00);
	nt36532_write(ctx, 0x9d, 0x01);
	nt36532_write(ctx, 0xb2, 0x80);
	nt36532_write(ctx, 0xb3, 0x00);
}

/*
 * The on-command of the TB371FC stock tree (ZUI 16.0.474), without its
 * sleep-out and display-on. Every write is a DCS write, as there.
 */
static void tb371fc_tianma_init(struct mipi_dsi_multi_context *ctx)
{
	mipi_dsi_dcs_write_seq_multi(ctx, 0xff, 0x20);
	mipi_dsi_dcs_write_seq_multi(ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x32, 0x72);

	mipi_dsi_dcs_write_seq_multi(ctx, 0xff, 0x10);
	mipi_dsi_dcs_write_seq_multi(ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x3b, 0x03, 0xb8, 0x1a, 0x0a, 0x0a, 0x00);

	mipi_dsi_dcs_write_seq_multi(ctx, 0xff, 0x27);
	mipi_dsi_dcs_write_seq_multi(ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x13, 0x06);
	mipi_dsi_dcs_write_seq_multi(ctx, 0xd0, 0x31);
	mipi_dsi_dcs_write_seq_multi(ctx, 0xd1, 0x84);
	mipi_dsi_dcs_write_seq_multi(ctx, 0xd2, 0x38);

	mipi_dsi_dcs_write_seq_multi(ctx, 0xff, 0x25);
	mipi_dsi_dcs_write_seq_multi(ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x0f, 0x20);

	mipi_dsi_dcs_write_seq_multi(ctx, 0xff, 0x23);
	mipi_dsi_dcs_write_seq_multi(ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(ctx, 0xbc, 0x04, 0x00, 0x3c);

	mipi_dsi_dcs_write_seq_multi(ctx, 0xff, 0x10);
	mipi_dsi_dcs_write_seq_multi(ctx, 0xfb, 0x01);

	mipi_dsi_dcs_write_seq_multi(ctx, 0xff, 0x23);
	mipi_dsi_dcs_write_seq_multi(ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x00, 0x60);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x07, 0x20);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x08, 0x01);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x09, 0xc2);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x10, 0x00);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x11, 0x03);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x12, 0x41);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x15, 0x64);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x16, 0x15);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x30, 0xff);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x31, 0xff);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x32, 0xff);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x33, 0xfc);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x34, 0xf9);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x35, 0xf5);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x36, 0xf2);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x37, 0xf0);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x38, 0xed);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x39, 0xeb);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x3a, 0xe8);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x3b, 0xe5);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x3d, 0xe3);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x3f, 0xe0);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x40, 0xde);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x41, 0xdb);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x58, 0xff);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x59, 0xff);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x5a, 0xfa);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x5b, 0xf7);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x5c, 0xf2);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x5d, 0xeb);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x5e, 0xe3);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x5f, 0xd9);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x60, 0xd1);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x61, 0xcc);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x62, 0xc7);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x63, 0xbf);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x64, 0xba);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x65, 0xb5);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x66, 0xb0);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x67, 0xab);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x19, 0x00);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x1a, 0x02);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x1b, 0x04);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x1c, 0x08);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x1d, 0x0e);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x1e, 0x14);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x1f, 0x18);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x20, 0x1e);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x21, 0x22);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x22, 0x26);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x23, 0x2a);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x24, 0x30);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x25, 0x34);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x26, 0x38);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x27, 0x3c);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x28, 0x3f);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x29, 0x10);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x2b, 0x28);

	mipi_dsi_dcs_write_seq_multi(ctx, 0xff, 0x10);
	mipi_dsi_dcs_write_seq_multi(ctx, 0xfb, 0x01);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x51, 0x07, 0xff);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x53, 0x2c);
	mipi_dsi_dcs_write_seq_multi(ctx, 0x55, 0x01);
}

static int nt36532_prepare(struct drm_panel *panel)
{
	struct nt36532 *nt = to_nt36532(panel);
	struct mipi_dsi_multi_context ctx = { .dsi = nt->dsi };
	int ret;

	ret = regulator_enable(nt->vddi);
	if (ret)
		return ret;
	usleep_range(2000, 3000);

	ret = regulator_enable(nt->avdd);
	if (ret)
		goto err_vddi;
	usleep_range(2000, 3000);
	ret = regulator_enable(nt->avee);
	if (ret)
		goto err_vsp;

	gpiod_set_value_cansleep(nt->reset_gpio, 1);
	usleep_range(10000, 11000);
	gpiod_set_value_cansleep(nt->reset_gpio, 0);
	usleep_range(10000, 11000);
	gpiod_set_value_cansleep(nt->reset_gpio, 1);
	usleep_range(10000, 11000);
	gpiod_set_value_cansleep(nt->reset_gpio, 0);
	usleep_range(10000, 11000);

	nt->desc->init(&ctx);
	mipi_dsi_dcs_exit_sleep_mode_multi(&ctx);
	mipi_dsi_msleep(&ctx, 150);
	mipi_dsi_dcs_set_display_on_multi(&ctx);
	mipi_dsi_msleep(&ctx, 20);
	if (nt->desc->send_pps) {
		struct drm_dsc_picture_parameter_set pps;

		drm_dsc_pps_payload_pack(&pps, &nt->dsc);
		mipi_dsi_picture_parameter_set_multi(&ctx, &pps);
		mipi_dsi_compression_mode_multi(&ctx, true);
	}
	if (ctx.accum_err) {
		ret = ctx.accum_err;
		goto err_reset;
	}

	return 0;

err_reset:
	gpiod_set_value_cansleep(nt->reset_gpio, 1);
	regulator_disable(nt->avee);
err_vsp:
	regulator_disable(nt->avdd);
err_vddi:
	regulator_disable(nt->vddi);
	return ret;
}

static int nt36532_unprepare(struct drm_panel *panel)
{
	struct nt36532 *nt = to_nt36532(panel);
	struct mipi_dsi_multi_context ctx = { .dsi = nt->dsi };

	mipi_dsi_dcs_set_display_off_multi(&ctx);
	mipi_dsi_msleep(&ctx, 20);
	mipi_dsi_dcs_enter_sleep_mode_multi(&ctx);
	mipi_dsi_msleep(&ctx, 120);

	gpiod_set_value_cansleep(nt->reset_gpio, 1);
	usleep_range(5000, 6000);
	regulator_disable(nt->avee);
	usleep_range(2000, 3000);
	regulator_disable(nt->avdd);
	regulator_disable(nt->vddi);

	return 0;
}

static int nt36532_get_modes(struct drm_panel *panel,
			     struct drm_connector *connector)
{
	struct nt36532 *nt = to_nt36532(panel);

	return drm_connector_helper_get_modes_fixed(connector, nt->desc->mode);
}

static const struct drm_panel_funcs nt36532_funcs = {
	.prepare = nt36532_prepare,
	.unprepare = nt36532_unprepare,
	.get_modes = nt36532_get_modes,
};

/*
 * Each link carries one stripe, compressed to 8 bits per pixel in two
 * slices of 20 lines, with the DSC 1.1 rate control.
 */
static int nt36532_dsc_init(struct nt36532 *nt)
{
	struct drm_dsc_config *dsc = &nt->dsc;
	int ret;

	dsc->dsc_version_major = 1;
	dsc->dsc_version_minor = 1;
	dsc->pic_width = nt->desc->mode->hdisplay / 2;
	dsc->pic_height = nt->desc->mode->vdisplay;
	dsc->slice_count = 2;
	dsc->slice_width = dsc->pic_width / dsc->slice_count;
	dsc->slice_height = 20;
	dsc->bits_per_component = 8;
	dsc->bits_per_pixel = 8 << 4;
	dsc->line_buf_depth = 9;
	dsc->block_pred_enable = true;
	dsc->convert_rgb = true;

	drm_dsc_set_const_params(dsc);
	drm_dsc_set_rc_buf_thresh(dsc);
	ret = drm_dsc_setup_rc_params(dsc, DRM_DSC_1_1_PRE_SCR);
	if (ret)
		return ret;
	/* The panel's decoder takes the offset for 20-line slices. */
	dsc->first_line_bpg_offset = 13;
	dsc->initial_scale_value = drm_dsc_initial_scale_value(dsc);

	return drm_dsc_compute_rc_parameters(dsc);
}

static void nt36532_setup_link(struct nt36532 *nt, struct mipi_dsi_device *dsi)
{
	dsi->lanes = 4;
	dsi->hs_rate = nt->desc->hs_rate;
	dsi->dsc = &nt->dsc;
	dsi->format = MIPI_DSI_FMT_RGB888;
	dsi->mode_flags = nt->desc->mode_flags;
	mipi_dsi_set_drvdata(dsi, nt);
}

/* The host of the second link, when it is not the panel's own. */
static int nt36532_add_second_link(struct nt36532 *nt)
{
	const struct mipi_dsi_device_info info = { .type = "nt36532-link1" };
	struct device *dev = &nt->dsi->dev;
	struct mipi_dsi_host *host;
	struct device_node *np;

	np = of_graph_get_remote_node(dev->of_node, 1, -1);
	if (!np)
		return 0;
	host = of_find_mipi_dsi_host_by_node(np);
	of_node_put(np);
	if (!host)
		return dev_err_probe(dev, -EPROBE_DEFER, "no host for the second link\n");

	nt->dsi1 = devm_mipi_dsi_device_register_full(dev, host, &info);
	if (IS_ERR(nt->dsi1))
		return dev_err_probe(dev, PTR_ERR(nt->dsi1),
				     "cannot add the second link\n");
	nt36532_setup_link(nt, nt->dsi1);

	return 0;
}

static int nt36532_probe(struct mipi_dsi_device *dsi)
{
	struct device *dev = &dsi->dev;
	struct nt36532 *nt;
	int ret;

	nt = devm_drm_panel_alloc(dev, struct nt36532, panel, &nt36532_funcs,
				  DRM_MODE_CONNECTOR_DSI);
	if (IS_ERR(nt))
		return PTR_ERR(nt);

	nt->desc = of_device_get_match_data(dev);
	nt->dsi = dsi;

	ret = nt36532_dsc_init(nt);
	if (ret)
		return dev_err_probe(dev, ret, "invalid DSC configuration\n");

	nt->vddi = devm_regulator_get(dev, "vddi");
	if (IS_ERR(nt->vddi))
		return dev_err_probe(dev, PTR_ERR(nt->vddi), "no vddi\n");
	nt->avdd = devm_regulator_get(dev, "avdd");
	if (IS_ERR(nt->avdd))
		return dev_err_probe(dev, PTR_ERR(nt->avdd), "no avdd\n");
	nt->avee = devm_regulator_get(dev, "avee");
	if (IS_ERR(nt->avee))
		return dev_err_probe(dev, PTR_ERR(nt->avee), "no avee\n");

	/* Hold the panel in reset until it is prepared. */
	nt->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(nt->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(nt->reset_gpio),
				     "no reset gpio\n");

	ret = drm_panel_of_backlight(&nt->panel);
	if (ret)
		return dev_err_probe(dev, ret, "no backlight\n");

	nt36532_setup_link(nt, dsi);
	ret = nt36532_add_second_link(nt);
	if (ret)
		return ret;
	nt->panel.prepare_prev_first = nt->desc->prepare_prev_first;

	drm_panel_add(&nt->panel);

	ret = mipi_dsi_attach(dsi);
	if (ret) {
		drm_panel_remove(&nt->panel);
		return dev_err_probe(dev, ret, "cannot attach to the host\n");
	}
	if (nt->dsi1) {
		ret = mipi_dsi_attach(nt->dsi1);
		if (ret) {
			mipi_dsi_detach(dsi);
			drm_panel_remove(&nt->panel);
			return dev_err_probe(dev, ret,
					     "cannot attach to the second host\n");
		}
	}

	return 0;
}

static void nt36532_remove(struct mipi_dsi_device *dsi)
{
	struct nt36532 *nt = mipi_dsi_get_drvdata(dsi);

	if (nt->dsi1)
		mipi_dsi_detach(nt->dsi1);
	mipi_dsi_detach(dsi);
	drm_panel_remove(&nt->panel);
}

/* The 144 Hz mode; the frame is 2 x 1472 pixels wide, one stripe per link. */
static const struct drm_display_mode tb373fu_tianma_mode = {
	DRM_MODE("2944x1840", DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED,
		 890618, 2944, 2944 + 36, 2944 + 36 + 6, 2944 + 36 + 6 + 31, 0,
		 1840, 1840 + 26, 1840 + 26 + 2, 1840 + 26 + 2 + 182, 0, 0),
	.width_mm = 274,
	.height_mm = 171,
};

static const struct nt36532_desc tb373fu_tianma = {
	.mode = &tb373fu_tianma_mode,
	.hs_rate = 998137000,
	.mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_SYNC_PULSE |
		      MIPI_DSI_MODE_LPM,
	.init = tb373fu_tianma_init,
};

/*
 * The 120 Hz mode of the stock tree. Each link carries 1472 pixels with
 * porches of 201, 12 and 60; the host halves the horizontal timings of the
 * full frame for each of its two links.
 */
static const struct drm_display_mode tb371fc_tianma_mode = {
	DRM_MODE("2944x1840", DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED,
		 (2944 + 402 + 24 + 120) * (1840 + 26 + 2 + 182) * 120 / 1000,
		 2944, 2944 + 402, 2944 + 402 + 24, 2944 + 402 + 24 + 120, 0,
		 1840, 1840 + 26, 1840 + 26 + 2, 1840 + 26 + 2 + 182, 0, 0),
	.width_mm = 274,
	.height_mm = 171,
};

static const struct nt36532_desc tb371fc_tianma = {
	.mode = &tb371fc_tianma_mode,
	.hs_rate = 1130000000,
	.mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_BURST |
		      MIPI_DSI_MODE_LPM,
	.init = tb371fc_tianma_init,
	.prepare_prev_first = true,
	.send_pps = true,
};

static const struct of_device_id nt36532_of_match[] = {
	{ .compatible = "lenovo,tb371fc-tianma-nt36532", .data = &tb371fc_tianma },
	{ .compatible = "lenovo,tb373fu-tianma-nt36532", .data = &tb373fu_tianma },
	{ }
};
MODULE_DEVICE_TABLE(of, nt36532_of_match);

static struct mipi_dsi_driver nt36532_driver = {
	.probe = nt36532_probe,
	.remove = nt36532_remove,
	.driver = {
		.name = "panel-novatek-nt36532",
		.of_match_table = nt36532_of_match,
	},
};
module_mipi_dsi_driver(nt36532_driver);

MODULE_DESCRIPTION("Novatek NT36532 DSI panel driver");
MODULE_LICENSE("GPL");
