/* SPDX-License-Identifier: GPL-2.0-or-later */

#include "gtest/gtest.h"

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <glib/gstdio.h>
#include <gtk/gtk.h>

#include "cache.h"
#include "filedata.h"
#include "filefilter.h"
#include "options.h"
#include "thumb-standard.h"
#include "thumb.h"
#include "view-file.h"
#include "view-file/view-file-icon.h"
#include "view-file/view-file-thumbnail.h"

namespace
{

void drain_events()
{
	for (int i = 0; i < 200; ++i)
		{
		while (g_main_context_iteration(nullptr, FALSE)) {}
		g_usleep(1000);
		}
}

void collect_thumbnail_sizes(GtkWidget *widget, std::vector<std::pair<int, int>> &sizes)
{
	if (GTK_IS_PICTURE(widget))
		{
		if (auto *paintable = gtk_picture_get_paintable(GTK_PICTURE(widget)))
			{
			sizes.emplace_back(gdk_paintable_get_intrinsic_width(paintable), gdk_paintable_get_intrinsic_height(paintable));
			}
		}
	for (auto *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child))
		{
		collect_thumbnail_sizes(child, sizes);
		}
}

TEST(FileIconView, HighResolutionThumbnailsKeepTheirLogicalSize)
{
	if (!gtk_init_check() || !gdk_display_get_default()) GTEST_SKIP() << "Requires a display";
	if (!options) options = conf_options_new();
	setup_default_options(options);
	filter_add_defaults();
	filter_rebuild();
	const auto saved_size = options->thumbnails.size;
	options->thumbnails.size = {96, 72};

	g_autofree gchar *directory = g_dir_make_tmp("geeqie-icon-view-XXXXXX", nullptr);
	ASSERT_NE(directory, nullptr);
	g_autofree gchar *large_path = g_build_filename(directory, "large.jpg", nullptr);
	g_autofree gchar *small_path = g_build_filename(directory, "small.jpg", nullptr);

	// Thumbnails already loaded for a display with twice the scale, and of a small image.
	const auto preload = [](const gchar *path, gint width, gint height)
	{
		EXPECT_TRUE(g_file_set_contents(path, "", 0, nullptr));
		FileData *fd = file_data_new_group(path);
		g_clear_object(&fd->thumb_pixbuf);
		fd->thumb_pixbuf = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, width, height);
		gdk_pixbuf_fill(fd->thumb_pixbuf, 0x808080ff);
		thumb_pixbuf_set_requested_size(fd->thumb_pixbuf, 192, 144);
		return fd;
	};
	FileData *large = preload(large_path, 192, 128);
	FileData *small = preload(small_path, 40, 30);

	auto *window = gtk_window_new();
	gtk_window_set_default_size(GTK_WINDOW(window), 600, 400);
	auto *vf = vf_new(FILEVIEW_ICON, nullptr);
	gtk_window_set_child(GTK_WINDOW(window), vf->widget);
	FileData *dir_fd = file_data_new_dir(directory);
	ASSERT_TRUE(vf_set_fd(vf, dir_fd));
	gtk_window_present(GTK_WINDOW(window));
	drain_events();

	// Thumbnails are loaded at the display scale.
	gint request_width = 0;
	gint request_height = 0;
	vf_thumb_request_size(vf, request_width, request_height);
	const gint scale = gtk_widget_get_scale_factor(vf->listview);
	EXPECT_EQ(request_width, 96 * scale);
	EXPECT_EQ(request_height, 72 * scale);

	// The large thumbnail fits the configured size; the small image keeps its own.
	std::vector<std::pair<int, int>> sizes;
	collect_thumbnail_sizes(vf->widget, sizes);
	std::sort(sizes.begin(), sizes.end());
	const std::vector<std::pair<int, int>> expected{{40, 30}, {96, 64}};
	EXPECT_EQ(sizes, expected);

	gtk_window_destroy(GTK_WINDOW(window));
	file_data_unref(dir_fd);
	file_data_unref(large);
	file_data_unref(small);
	g_unlink(large_path);
	g_unlink(small_path);
	g_rmdir(directory);
	options->thumbnails.size = saved_size;
}

TEST(FileIconView, ScaleNotificationReloadsUndersizedThumbnailsWhileIdleAndLoading)
{
	if (!gtk_init_check() || !gdk_display_get_default()) GTEST_SKIP() << "Requires a display";
	if (!options) options = conf_options_new();
	filter_add_defaults();
	filter_rebuild();
	struct RestoreOptions
	{
		decltype(options->thumbnails) saved = options->thumbnails;
		~RestoreOptions() { options->thumbnails = saved; }
	} restore_options;
	options->thumbnails.size = {192, 144};
	options->thumbnails.spec_standard = TRUE;
	options->thumbnails.enable_caching = TRUE;
	options->thumbnails.cache_into_dirs = FALSE;
	g_autofree gchar *directory = g_dir_make_tmp("geeqie-icon-scale-XXXXXX", nullptr);
	ASSERT_NE(directory, nullptr);
	g_autofree gchar *path = g_build_filename(directory, "image.png", nullptr);
	g_autoptr(GdkPixbuf) source = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, 1152, 768);
	gdk_pixbuf_fill(source, 0x2040c0ff);
	ASSERT_TRUE(gdk_pixbuf_save(source, path, "png", nullptr, nullptr));
	auto fd = FileData::new_group(path);
	auto dir_fd = FileData::new_dir(directory);
	std::unique_ptr<GtkWidget, void (*)(GtkWidget *)> window(gtk_window_new(),
		+[](GtkWidget *widget) { gtk_window_destroy(GTK_WINDOW(widget)); });
	gtk_window_set_default_size(GTK_WINDOW(window.get()), 600, 400);
	auto *vf = vf_new(FILEVIEW_ICON, nullptr);
	gtk_window_set_child(GTK_WINDOW(window.get()), vf->widget);
	ASSERT_TRUE(vf_set_fd(vf, dir_fd));
	gtk_window_present(GTK_WINDOW(window.get()));
	drain_events();
	gint width;
	gint height;
	vf_thumb_request_size(vf, width, height);

	for (bool loading : {false, true})
		{
		// Represent a thumbnail left over from a lower display scale.
		g_clear_object(&fd->thumb_pixbuf);
		fd->thumb_pixbuf = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, 48, 32);
		gdk_pixbuf_fill(fd->thumb_pixbuf, 0xff0000ff);
		thumb_pixbuf_set_requested_size(fd->thumb_pixbuf, 48, 36);
		vf_set_thumb_fd(vf, fd);
		if (loading)
			{
			vf_thumb_update(vf);
			EXPECT_TRUE(vf->thumbs_running);
			}
		// Exercise the monitor-scale notification, including during a pending load.
		g_object_notify(G_OBJECT(vf->listview), "scale-factor");
		const gint64 deadline = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND;
		do
			{
			g_main_context_iteration(nullptr, FALSE);
			g_usleep(1000);
			}
		while ((!thumb_pixbuf_satisfies(fd->thumb_pixbuf, width, height) || vf->thumbs_running) &&
		       g_get_monotonic_time() < deadline);
		ASSERT_NE(fd->thumb_pixbuf, nullptr);
		EXPECT_TRUE(thumb_pixbuf_satisfies(fd->thumb_pixbuf, width, height));
		EXPECT_EQ(gdk_pixbuf_get_width(fd->thumb_pixbuf), width);
		// Scaling an existing standard cache can round the aspect ratio by one pixel.
		EXPECT_NEAR(gdk_pixbuf_get_height(fd->thumb_pixbuf), width * 2 / 3, 1);
		EXPECT_FALSE(vf->thumbs_running);
		std::vector<std::pair<int, int>> sizes;
		collect_thumbnail_sizes(vf->widget, sizes);
		ASSERT_EQ(sizes.size(), 1U);
		EXPECT_EQ(sizes[0].first, 192);
		EXPECT_NEAR(sizes[0].second, 128, 1);
		}
	window.reset();
	cache_remove_thumbnails(path);
	g_unlink(path);
	g_rmdir(directory);
}

TEST(FileIconView, ThumbnailsLoadInParallel)
{
	if (!gtk_init_check() || !gdk_display_get_default()) GTEST_SKIP() << "Requires a display";
	if (!options) options = conf_options_new();
	setup_default_options(options);
	filter_add_defaults();
	filter_rebuild();
	ASSERT_GE(vf_thumbnail_max_loads(), 2U);

	g_autofree gchar *directory = g_dir_make_tmp("geeqie-icon-parallel-XXXXXX", nullptr);
	ASSERT_NE(directory, nullptr);
	std::vector<std::string> paths;
	for (gint i = 0; i < 8; ++i)
		{
		g_autofree gchar *name = g_strdup_printf("image-%d.png", i);
		g_autofree gchar *path = g_build_filename(directory, name, nullptr);
		g_autoptr(GdkPixbuf) pixbuf = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, 900, 600);
		gdk_pixbuf_fill(pixbuf, 0x204080ff + (i << 8));
		ASSERT_TRUE(gdk_pixbuf_save(pixbuf, path, "png", nullptr, nullptr));
		paths.emplace_back(path);
		}

	auto *window = gtk_window_new();
	gtk_window_set_default_size(GTK_WINDOW(window), 1200, 900);
	auto *vf = vf_new(FILEVIEW_ICON, nullptr);
	gtk_window_set_child(GTK_WINDOW(window), vf->widget);
	gtk_window_present(GTK_WINDOW(window));
	FileData *dir_fd = file_data_new_dir(directory);
	ASSERT_TRUE(vf_set_fd(vf, dir_fd));

	// Several new thumbnails are generated at once, within the limit.
	gsize most_loads = 0;
	const gint64 deadline = g_get_monotonic_time() + (20 * G_TIME_SPAN_SECOND);
	gint request_width = 0;
	gint request_height = 0;
	const auto all_loaded = [&]()
	{
		vf_thumb_request_size(vf, request_width, request_height);
		if (vf_count(vf) != paths.size()) return false;
		for (GList *work = vf->list; work; work = work->next)
			{
			auto *fd = static_cast<FileData *>(work->data);
			if (!thumb_pixbuf_satisfies(fd->thumb_pixbuf, request_width, request_height)) return false;
			}
		return true;
	};
	while (g_get_monotonic_time() < deadline && !all_loaded())
		{
		g_main_context_iteration(nullptr, FALSE);
		most_loads = std::max(most_loads, vf_thumbnail_loads(vf));
		g_usleep(500);
		}
	EXPECT_TRUE(all_loaded());
	EXPECT_GT(most_loads, 1U);
	EXPECT_LE(most_loads, vf_thumbnail_max_loads());

	// Stopping cancels every running load.
	vf_thumb_stop(vf);
	EXPECT_EQ(vf_thumbnail_loads(vf), 0U);

	gtk_window_destroy(GTK_WINDOW(window));
	file_data_unref(dir_fd);
	for (const auto &path : paths)
		{
		cache_remove_thumbnails(path.c_str());
		g_unlink(path.c_str());
		}
	g_rmdir(directory);
}

/* Creates a JPEG with photo-like detail, so it compresses and decodes like a photo */
void write_photo(const gchar *path, gint width, gint height, guint seed)
{
	g_autoptr(GdkPixbuf) pixbuf = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, width, height);
	guchar *pixels = gdk_pixbuf_get_pixels(pixbuf);
	const gint rowstride = gdk_pixbuf_get_rowstride(pixbuf);
	guint noise = seed * 2654435761U;
	for (gint y = 0; y < height; ++y)
		{
		for (gint x = 0; x < width; ++x)
			{
			noise = (noise * 1103515245U) + 12345U;
			guchar *p = pixels + (y * rowstride) + (x * 3);
			p[0] = static_cast<guchar>(((x * 255) / width) ^ (noise >> 26));
			p[1] = static_cast<guchar>(((y * 255) / height) + (noise >> 27));
			p[2] = static_cast<guchar>((seed * 37) + ((x + y) >> 4));
			}
		}
	ASSERT_TRUE(gdk_pixbuf_save(pixbuf, path, "jpeg", nullptr, "quality", "90", nullptr));
}

/**
 * Measures how long the icon view takes to show thumbnails.
 * Run with an empty, private cache:
 *   XDG_CACHE_HOME=$(mktemp -d) geeqie --run-unit-tests \
 *     --gtest_also_run_disabled_tests --gtest_filter='*ThumbnailLoadingBenchmark*'
 * GQ_BENCH_DIR reuses a folder of images between runs.
 */
TEST(FileIconView, DISABLED_ThumbnailLoadingBenchmark)
{
	if (!gtk_init_check() || !gdk_display_get_default()) GTEST_SKIP() << "Requires a display";
	if (!options) options = conf_options_new();
	setup_default_options(options);
	filter_add_defaults();
	filter_rebuild();

	constexpr gint count = 48;
	const gchar *bench_dir = g_getenv("GQ_BENCH_DIR");
	g_autofree gchar *directory = bench_dir ? g_strdup(bench_dir) : g_dir_make_tmp("geeqie-thumb-bench-XXXXXX", nullptr);
	ASSERT_NE(directory, nullptr);
	g_mkdir_with_parents(directory, 0700);
	for (gint i = 0; i < count; ++i)
		{
		g_autofree gchar *name = g_strdup_printf("photo-%02d.jpg", i);
		g_autofree gchar *path = g_build_filename(directory, name, nullptr);
		if (!g_file_test(path, G_FILE_TEST_EXISTS)) write_photo(path, 4000, 3000, i);
		}

	auto *window = gtk_window_new();
	gtk_window_set_default_size(GTK_WINDOW(window), 1200, 900);
	auto *vf = vf_new(FILEVIEW_ICON, nullptr);
	gtk_window_set_child(GTK_WINDOW(window), vf->widget);
	gtk_window_present(GTK_WINDOW(window));
	FileData *dir_fd = file_data_new_dir(directory);

	const auto visible_done = [vf]()
	{
		gint width;
		gint height;
		vf_thumb_request_size(vf, width, height);
		const auto visible = vficon_thumb_visible(vf);
		return !visible.empty() && std::all_of(visible.begin(), visible.end(), [width, height](FileData *fd)
			{ return thumb_pixbuf_satisfies(fd->thumb_pixbuf, width, height); });
	};

	const auto measure = [&](const gchar *label, const std::function<void()> &start_loading)
	{
		const gint64 start = g_get_monotonic_time();
		gint64 visible_time = 0;
		start_loading();
		while (g_get_monotonic_time() - start < 120 * G_USEC_PER_SEC)
			{
			g_main_context_iteration(nullptr, TRUE);
			if (!visible_time && visible_done()) visible_time = g_get_monotonic_time();
			if (visible_time && !vf->thumbs_running) break;
			}
		const gint64 end = g_get_monotonic_time();
		g_print("THUMB_BENCH %s visible=%zu scale=%d visible_ms=%.0f queue_ms=%.0f\n", label,
		        vficon_thumb_visible(vf).size(), gtk_widget_get_scale_factor(vf->listview),
		        (visible_time - start) / 1000.0, (end - start) / 1000.0);
		EXPECT_NE(visible_time, 0);
	};

	// Opening the folder starts loading; with an empty cache every thumbnail is generated.
	measure("cold", [&]() { ASSERT_TRUE(vf_set_fd(vf, dir_fd)); });

	// The thumbnails are now cached on disk; drop them from memory only.
	thumb_std_wait_for_saves();
	measure("warm", [&]()
		{
		vf_thumb_stop(vf);
		for (GList *work = vf->list; work; work = work->next) g_clear_object(&static_cast<FileData *>(work->data)->thumb_pixbuf);
		vf_thumb_update(vf);
		});

	gtk_window_destroy(GTK_WINDOW(window));
	file_data_unref(dir_fd);
}

} // namespace
