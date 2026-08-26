#include "Slideshow.h"

#include <algorithm>
#include <Arduino.h>
#include <SD_MMC.h>
#include <esp_heap_caps.h>
#include <img_converters.h>
#include <strings.h>

namespace {

constexpr char IMAGE_DIRECTORY[] = "/images";
constexpr size_t MAX_IMAGES = 64;
constexpr size_t MAX_MEDIA_SIZE = 4 * 1024 * 1024;
constexpr uint16_t VIEW_SIZE = 400;
constexpr uint16_t SCREEN_SIZE = 480;
constexpr uint16_t MAX_DECODE_SIZE = 1024;
constexpr uint16_t MAX_GIF_DIMENSION = 480;

String image_paths[MAX_IMAGES];
size_t image_count = 0;
size_t next_image = 0;
lv_obj_t *image_object = nullptr;
lv_obj_t *image_parent = nullptr;
// LVGL needs the old descriptor unchanged while deleting and invalidating it.
lv_img_dsc_t image_descriptors[2] = {};
uint8_t *image_pixels = nullptr;
uint8_t *gif_data = nullptr;
uint16_t image_width = 0;
uint16_t image_height = 0;
uint8_t active_descriptor = 0;
bool image_cover = false;
const char *last_error = "";

bool is_jpeg(const char *name) {
  const char *extension = strrchr(name, '.');
  return extension &&
         (!strcasecmp(extension, ".jpg") || !strcasecmp(extension, ".jpeg"));
}

bool is_gif(const char *name) {
  const char *extension = strrchr(name, '.');
  return extension && !strcasecmp(extension, ".gif");
}

bool is_supported_image(const char *name) {
  return is_jpeg(name) || is_gif(name);
}

bool gif_info(const uint8_t *data, size_t length, uint16_t &width,
              uint16_t &height) {
  if (length < 14 || memcmp(data, "GIF89a", 6) || !(data[10] & 0x80) ||
      data[length - 1] != 0x3B) {
    return false;
  }
  const size_t color_table_bytes = 3U << ((data[10] & 0x07) + 1);
  if (13 + color_table_bytes >= length) {
    return false;
  }
  width = data[6] | (data[7] << 8);
  height = data[8] | (data[9] << 8);
  return width && height && width <= MAX_GIF_DIMENSION &&
         height <= MAX_GIF_DIMENSION;
}

String make_image_path(const char *directory, const char *name) {
  if (directory == nullptr || name == nullptr) {
    return String();
  }
  if (strlen(directory) == 0) {
    return String("/") + name;
  }
  const size_t len = strlen(directory);
  if (directory[len - 1] == '/') {
    return String(directory) + name;
  }
  return String(directory) + "/" + name;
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
    if (marker == 0xD8 || marker == 0xD9 ||
        (marker >= 0xD0 && marker <= 0xD7)) {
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
         ((width >> shift) > MAX_DECODE_SIZE ||
          (height >> shift) > MAX_DECODE_SIZE)) {
    ++shift;
  }
  return static_cast<jpg_scale_t>(shift);
}

void apply_zoom(lv_obj_t *object, uint16_t width, uint16_t height) {
  const uint32_t zoom_x =
      (static_cast<uint32_t>(image_cover ? SCREEN_SIZE : VIEW_SIZE) * 256) /
      width;
  const uint32_t zoom_y =
      (static_cast<uint32_t>(image_cover ? SCREEN_SIZE : VIEW_SIZE) * 256) /
      height;
  const uint32_t requested_zoom =
      image_cover ? max(zoom_x, zoom_y) : min(zoom_x, zoom_y);
  lv_img_set_zoom(object, min<uint32_t>(requested_zoom, UINT16_MAX));
}

void replace_image(lv_obj_t *new_object, uint8_t *new_pixels,
                   uint8_t *new_gif_data, uint16_t width, uint16_t height,
                   uint8_t new_descriptor) {
  if (image_object && lv_obj_is_valid(image_object)) {
    lv_obj_del(image_object);
  }
  free(image_pixels);
  free(gif_data);
  image_object = new_object;
  image_pixels = new_pixels;
  gif_data = new_gif_data;
  image_width = width;
  image_height = height;
  active_descriptor = new_descriptor;
  lv_obj_clear_flag(image_object, LV_OBJ_FLAG_HIDDEN);
  lv_obj_clear_flag(image_object, LV_OBJ_FLAG_CLICKABLE |
                                      LV_OBJ_FLAG_SCROLLABLE |
                                      LV_OBJ_FLAG_SCROLL_CHAIN);
  lv_obj_align(image_object, LV_ALIGN_CENTER, 0, 0);
  lv_obj_invalidate(image_parent);
}

bool load_jpeg(const String &path) {
  File file = SD_MMC.open(path, FILE_READ);
  if (!file || file.isDirectory()) {
    last_error = "Cannot open JPG file";
    printf("Slideshow: cannot open %s\r\n", path.c_str());
    return false;
  }

  const size_t file_size = file.size();
  if (!file_size || file_size > MAX_MEDIA_SIZE) {
    last_error = "JPG is empty or larger than 4 MB";
    printf("Slideshow: %s is empty or larger than 4 MB\r\n", path.c_str());
    file.close();
    return false;
  }

  uint8_t *jpeg = static_cast<uint8_t *>(
      heap_caps_malloc(file_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!jpeg) {
    last_error = "Not enough PSRAM for JPG";
    printf("Slideshow: cannot allocate memory for %s\r\n", path.c_str());
    file.close();
    return false;
  }
  if (file.read(jpeg, file_size) != file_size) {
    last_error = "Cannot read JPG file";
    printf("Slideshow: cannot read %s\r\n", path.c_str());
    free(jpeg);
    file.close();
    return false;
  }
  file.close();

  uint16_t source_width = 0;
  uint16_t source_height = 0;
  if (!jpeg_size(jpeg, file_size, source_width, source_height)) {
    last_error = "Invalid or unsupported JPG";
    printf("Slideshow: invalid JPEG %s\r\n", path.c_str());
    free(jpeg);
    return false;
  }

  const jpg_scale_t scale = choose_scale(source_width, source_height);
  const uint16_t width = source_width >> static_cast<uint8_t>(scale);
  const uint16_t height = source_height >> static_cast<uint8_t>(scale);
  if (!width || !height || width > MAX_DECODE_SIZE ||
      height > MAX_DECODE_SIZE) {
    last_error = "JPG dimensions are too large";
    printf("Slideshow: %s is too large (%ux%u)\r\n", path.c_str(),
           source_width, source_height);
    free(jpeg);
    return false;
  }

  const size_t pixel_bytes = static_cast<size_t>(width) * height * 2;
  uint8_t *pixels = static_cast<uint8_t *>(
      heap_caps_malloc(pixel_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!pixels) {
    last_error = "Not enough PSRAM for decoded JPG";
    printf("Slideshow: cannot allocate decoded image for %s\r\n",
           path.c_str());
    free(jpeg);
    return false;
  }
  if (!jpg2rgb565(jpeg, file_size, pixels, scale)) {
    last_error = "JPG decode failed; use baseline JPG";
    printf("Slideshow: decode failed for %s\r\n", path.c_str());
    free(pixels);
    free(jpeg);
    return false;
  }
  free(jpeg);

  lv_obj_t *new_object = lv_img_create(image_parent);
  lv_obj_add_flag(new_object, LV_OBJ_FLAG_HIDDEN);

  const uint8_t new_descriptor = active_descriptor ^ 1;
  lv_img_dsc_t &descriptor = image_descriptors[new_descriptor];
  descriptor = {};
  descriptor.header.always_zero = 0;
  descriptor.header.cf = LV_IMG_CF_TRUE_COLOR;
  descriptor.header.w = width;
  descriptor.header.h = height;
  descriptor.data_size = pixel_bytes;
  descriptor.data = pixels;

  lv_img_set_src(new_object, &descriptor);
  apply_zoom(new_object, width, height);
  replace_image(new_object, pixels, nullptr, width, height, new_descriptor);

  last_error = "";
  printf("Slideshow: showing %s (%ux%u)\r\n", path.c_str(), width, height);
  return true;
}

bool load_gif(const String &path) {
  File file = SD_MMC.open(path, FILE_READ);
  if (!file || file.isDirectory()) {
    last_error = "Cannot open GIF file";
    printf("Slideshow: cannot open %s\r\n", path.c_str());
    return false;
  }

  const size_t file_size = file.size();
  if (file_size < 10 || file_size > MAX_MEDIA_SIZE) {
    last_error = "GIF is invalid or larger than 4 MB";
    file.close();
    return false;
  }

  uint8_t *data = static_cast<uint8_t *>(
      heap_caps_malloc(file_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!data) {
    last_error = "Not enough PSRAM for GIF";
    file.close();
    return false;
  }
  if (file.read(data, file_size) != file_size) {
    last_error = "Cannot read GIF file";
    free(data);
    file.close();
    return false;
  }
  file.close();

  uint16_t width = 0;
  uint16_t height = 0;
  if (!gif_info(data, file_size, width, height)) {
    last_error = "GIF must be GIF89a and no larger than 480x480";
    free(data);
    return false;
  }

  const uint8_t new_descriptor = active_descriptor ^ 1;
  lv_img_dsc_t &descriptor = image_descriptors[new_descriptor];
  descriptor = {};
  descriptor.header.always_zero = 0;
  descriptor.header.cf = LV_IMG_CF_RAW;
  descriptor.header.w = width;
  descriptor.header.h = height;
  descriptor.data_size = file_size;
  descriptor.data = data;

  lv_obj_t *new_object = lv_gif_create(image_parent);
  lv_obj_add_flag(new_object, LV_OBJ_FLAG_HIDDEN);
  lv_gif_set_src(new_object, &descriptor);
  if (!reinterpret_cast<lv_gif_t *>(new_object)->gif) {
    last_error = "GIF decode failed";
    lv_obj_del(new_object);
    free(data);
    return false;
  }

  apply_zoom(new_object, width, height);
  replace_image(new_object, nullptr, data, width, height, new_descriptor);

  last_error = "";
  printf("Slideshow: showing GIF %s (%ux%u)\r\n", path.c_str(), width,
         height);
  return true;
}

} // namespace

bool Slideshow_Next() {
  if (!image_count) {
    last_error = "No JPG/JPEG/GIF files in /images";
    return false;
  }
  for (size_t attempts = 0; attempts < image_count; ++attempts) {
    const String &path = image_paths[next_image];
    next_image = (next_image + 1) % image_count;
    if ((is_gif(path.c_str()) ? load_gif(path) : load_jpeg(path))) {
      return true;
    }
  }
  return false;
}

void Slideshow_SetCover(bool cover) {
  image_cover = cover;
  if (image_object && lv_obj_is_valid(image_object) && image_width &&
      image_height) {
    apply_zoom(image_object, image_width, image_height);
    lv_obj_align(image_object, LV_ALIGN_CENTER, 0, 0);
    lv_obj_invalidate(image_parent);
  }
}

void Slideshow_Deinit() {
  if (image_object && lv_obj_is_valid(image_object)) {
    lv_obj_del(image_object);
  }
  image_object = nullptr;
  image_parent = nullptr;
  free(image_pixels);
  image_pixels = nullptr;
  free(gif_data);
  gif_data = nullptr;
  image_width = 0;
  image_height = 0;
  active_descriptor = 0;
  image_cover = false;
  image_descriptors[0] = {};
  image_descriptors[1] = {};
  for (size_t i = 0; i < image_count; ++i) {
    image_paths[i] = "";
  }
  image_count = 0;
  next_image = 0;
}

bool Slideshow_Init(lv_obj_t *parent) {
  Slideshow_Deinit();
  image_parent = parent;
  lv_obj_scroll_to(image_parent, 0, 0, LV_ANIM_OFF);
  lv_obj_clear_flag(image_parent, LV_OBJ_FLAG_SCROLLABLE);
  last_error = "";
  if (SD_MMC.cardType() == CARD_NONE) {
    last_error = "TF card is not mounted";
    printf("Slideshow: TF card is not available\r\n");
    return false;
  }

  File directory = SD_MMC.open(IMAGE_DIRECTORY);
  if (!directory || !directory.isDirectory()) {
    if (directory) {
      directory.close();
    }
    last_error = "Folder /images was not found";
    printf("Slideshow: create /images and copy JPG or GIF files into it\r\n");
    return false;
  }

  for (File file = directory.openNextFile(); file && image_count < MAX_IMAGES;
       file = directory.openNextFile()) {
    if (!file.isDirectory() && is_supported_image(file.name())) {
      image_paths[image_count++] = make_image_path(IMAGE_DIRECTORY, file.name());
      printf("Slideshow: found %s (%u bytes)\r\n", file.name(),
             static_cast<unsigned>(file.size()));
    }
    file.close();
  }
  directory.close();

  if (!image_count) {
    last_error = "No JPG/JPEG/GIF files in /images";
    printf("Slideshow: no JPG or GIF files found in %s\r\n",
           IMAGE_DIRECTORY);
    return false;
  }

  std::sort(image_paths, image_paths + image_count,
            [](const String &left, const String &right) {
              return strcasecmp(left.c_str(), right.c_str()) < 0;
            });

  if (!Slideshow_Next()) {
    Slideshow_Deinit();
    return false;
  }

  printf("Slideshow: found %u image(s)\r\n",
         static_cast<unsigned>(image_count));
  return true;
}

const char *Slideshow_LastError() { return last_error; }
