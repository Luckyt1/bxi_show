#include "Slideshow.h"

#include <algorithm>
#include <Arduino.h>
#include <SD_MMC.h>
#include <esp_heap_caps.h>
#include <img_converters.h>
#include <lvgl.h>
#include <strings.h>

namespace {

constexpr char IMAGE_DIRECTORY[] = "/images";
constexpr uint32_t SLIDE_TIME_MS = 5000;
constexpr size_t MAX_IMAGES = 64;
constexpr size_t MAX_JPEG_SIZE = 4 * 1024 * 1024;
constexpr uint16_t SCREEN_SIZE = 480;

String image_paths[MAX_IMAGES];
size_t image_count = 0;
size_t next_image = 0;
lv_obj_t *image_object = nullptr;
lv_img_dsc_t image_descriptor = {};
uint8_t *image_pixels = nullptr;

bool is_jpeg(const char *name) {
  const char *extension = strrchr(name, '.');
  return extension &&
         (!strcasecmp(extension, ".jpg") || !strcasecmp(extension, ".jpeg"));
}

bool jpeg_size(const uint8_t *data, size_t length, uint16_t &width,
               uint16_t &height) {
  if (length < 4 || data[0] != 0xFF || data[1] != 0xD8) {
    return false;
  }

  size_t offset = 2;
  while (offset + 4 <= length) {
    while (offset < length && data[offset] != 0xFF) {
      ++offset;
    }
    while (offset < length && data[offset] == 0xFF) {
      ++offset;
    }
    if (offset >= length) {
      break;
    }

    const uint8_t marker = data[offset++];
    if (marker == 0xD8 || marker == 0xD9 || (marker >= 0xD0 && marker <= 0xD7)) {
      continue;
    }
    if (offset + 2 > length) {
      break;
    }

    const size_t segment_length = (data[offset] << 8) | data[offset + 1];
    if (segment_length < 2 || offset + segment_length > length) {
      break;
    }

    const bool is_sof =
        (marker >= 0xC0 && marker <= 0xC3) ||
        (marker >= 0xC5 && marker <= 0xC7) ||
        (marker >= 0xC9 && marker <= 0xCB) ||
        (marker >= 0xCD && marker <= 0xCF);
    if (is_sof && segment_length >= 7) {
      height = (data[offset + 3] << 8) | data[offset + 4];
      width = (data[offset + 5] << 8) | data[offset + 6];
      return width && height;
    }
    offset += segment_length;
  }
  return false;
}

jpg_scale_t choose_scale(uint16_t width, uint16_t height) {
  uint8_t shift = 0;
  while (shift < 3 &&
         ((width >> shift) > SCREEN_SIZE || (height >> shift) > SCREEN_SIZE)) {
    ++shift;
  }
  return static_cast<jpg_scale_t>(shift);
}

bool load_jpeg(const String &path) {
  File file = SD_MMC.open(path, FILE_READ);
  if (!file || file.isDirectory()) {
    printf("Slideshow: cannot open %s\r\n", path.c_str());
    return false;
  }

  const size_t file_size = file.size();
  if (!file_size || file_size > MAX_JPEG_SIZE) {
    printf("Slideshow: %s is empty or larger than 4 MB\r\n", path.c_str());
    file.close();
    return false;
  }

  uint8_t *jpeg = static_cast<uint8_t *>(
      heap_caps_malloc(file_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!jpeg || file.read(jpeg, file_size) != file_size) {
    printf("Slideshow: cannot read %s\r\n", path.c_str());
    free(jpeg);
    file.close();
    return false;
  }
  file.close();

  uint16_t source_width = 0;
  uint16_t source_height = 0;
  if (!jpeg_size(jpeg, file_size, source_width, source_height)) {
    printf("Slideshow: invalid JPEG %s\r\n", path.c_str());
    free(jpeg);
    return false;
  }

  const jpg_scale_t scale = choose_scale(source_width, source_height);
  const uint16_t width = source_width >> static_cast<uint8_t>(scale);
  const uint16_t height = source_height >> static_cast<uint8_t>(scale);
  if (!width || !height || width > SCREEN_SIZE || height > SCREEN_SIZE) {
    printf("Slideshow: %s is too large (%ux%u)\r\n", path.c_str(),
           source_width, source_height);
    free(jpeg);
    return false;
  }

  const size_t pixel_bytes = static_cast<size_t>(width) * height * 2;
  uint8_t *pixels = static_cast<uint8_t *>(
      heap_caps_malloc(pixel_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!pixels || !jpg2rgb565(jpeg, file_size, pixels, scale)) {
    printf("Slideshow: decode failed for %s\r\n", path.c_str());
    free(pixels);
    free(jpeg);
    return false;
  }
  free(jpeg);

  uint8_t *old_pixels = image_pixels;
  image_pixels = pixels;
  image_descriptor.header.always_zero = 0;
  image_descriptor.header.cf = LV_IMG_CF_TRUE_COLOR;
  image_descriptor.header.w = width;
  image_descriptor.header.h = height;
  image_descriptor.data_size = pixel_bytes;
  image_descriptor.data = image_pixels;

  lv_img_set_src(image_object, &image_descriptor);
  const uint32_t requested_zoom = min<uint32_t>(
      (static_cast<uint32_t>(SCREEN_SIZE) * 256) / width,
      (static_cast<uint32_t>(SCREEN_SIZE) * 256) / height);
  const uint16_t zoom = min<uint32_t>(requested_zoom, UINT16_MAX);
  lv_img_set_zoom(image_object, zoom);
  lv_obj_align(image_object, LV_ALIGN_CENTER, 0, 0);
  free(old_pixels);

  printf("Slideshow: showing %s (%ux%u)\r\n", path.c_str(), width, height);
  return true;
}

bool show_next_image() {
  for (size_t attempts = 0; attempts < image_count; ++attempts) {
    const String &path = image_paths[next_image];
    next_image = (next_image + 1) % image_count;
    if (load_jpeg(path)) {
      return true;
    }
  }
  return false;
}

void slideshow_timer(lv_timer_t *) { show_next_image(); }

} // namespace

bool Slideshow_Init() {
  if (SD_MMC.cardType() == CARD_NONE) {
    printf("Slideshow: SD card is not available\r\n");
    return false;
  }

  File directory = SD_MMC.open(IMAGE_DIRECTORY);
  if (!directory || !directory.isDirectory()) {
    printf("Slideshow: create %s and copy JPG files into it\r\n",
           IMAGE_DIRECTORY);
    return false;
  }

  for (File file = directory.openNextFile(); file && image_count < MAX_IMAGES;
       file = directory.openNextFile()) {
    if (!file.isDirectory() && is_jpeg(file.name())) {
      image_paths[image_count++] = file.path();
    }
    file.close();
  }
  directory.close();

  if (!image_count) {
    printf("Slideshow: no JPG files found in %s\r\n", IMAGE_DIRECTORY);
    return false;
  }

  std::sort(image_paths, image_paths + image_count,
            [](const String &left, const String &right) {
              return strcasecmp(left.c_str(), right.c_str()) < 0;
            });

  lv_obj_clean(lv_scr_act());
  lv_obj_set_style_bg_color(lv_scr_act(), lv_color_black(), 0);
  image_object = lv_img_create(lv_scr_act());
  lv_img_set_antialias(image_object, true);

  if (!show_next_image()) {
    lv_obj_clean(lv_scr_act());
    return false;
  }

  lv_timer_create(slideshow_timer, SLIDE_TIME_MS, nullptr);
  printf("Slideshow: found %u image(s)\r\n",
         static_cast<unsigned>(image_count));
  return true;
}
