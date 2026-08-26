#pragma once

#include <lvgl.h>

// Loads JPG/JPEG/GIF files from /images on the TF card into the given parent.
bool Slideshow_Init(lv_obj_t *parent);
bool Slideshow_Next();
void Slideshow_SetCover(bool cover);
void Slideshow_Deinit();
const char *Slideshow_LastError();
