#include "bridge.h"
#include <moonbow/background.h>
#include <stdlib.h>
#include <string.h>
#include "moonbit.h"
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

static gpui_bg_stream *events;
static int32_t (*ask_call)(void *closure, int32_t page);
static void *ask_closure;
static const char *asked = "";

MOONBIT_FFI_EXPORT void *moonbow_webview_events(void) {
  events = gpui_bg_stream_create();
  return gpui_bg_stream_object(events);
}

MOONBIT_FFI_EXPORT void moonbow_webview_command(moonbit_bytes_t data) {
  moonbow_webview_perform(data, (size_t)Moonbit_array_length(data));
}

MOONBIT_FFI_EXPORT void moonbow_webview_install_ask(int32_t (*call)(void *, int32_t),
                                                    void *closure) {
  ask_call = call;
  ask_closure = closure;
}

MOONBIT_FFI_EXPORT moonbit_bytes_t moonbow_webview_asked(void) {
  size_t size = strlen(asked);
  moonbit_bytes_t out = moonbit_make_bytes_raw((int32_t)size);
  memcpy(out, asked, size);
  return out;
}

int moonbow_webview_ask(int32_t page, const char *url) {
  if (!ask_call) return 0;
  asked = url;
  moonbit_incref(ask_closure);
  int32_t allowed = ask_call(ask_closure, page);
  asked = "";
  return allowed != 0;
}

int moonbow_webview_next(const uint8_t **data, size_t *size, moonbow_webview_field *field) {
  const uint8_t *p = *data;
  if (*size < 4) return 0;
  size_t length = p[0] | (size_t)p[1] << 8 | (size_t)p[2] << 16 | (size_t)p[3] << 24;
  if (length > *size - 4) return 0;
  field->text = (const char *)p + 4;
  field->size = length;
  *data = p + 4 + length;
  *size -= 4 + length;
  return 1;
}

void moonbow_webview_emit(const moonbow_webview_field *fields, int count) {
  size_t size = 0;
  for (int i = 0; i < count; i++) size += 4 + fields[i].size;
  gpui_bg_message *message = gpui_bg_message_new(size);
  uint8_t *out = gpui_bg_message_data(message);
  for (int i = 0; i < count; i++) {
    size_t length = fields[i].size;
    for (int shift = 0; shift < 32; shift += 8) *out++ = (uint8_t)(length >> shift);
    if (length) memcpy(out, fields[i].text, length);
    out += length;
  }
  gpui_bg_stream_push_message(events, message);
}

int moonbow_webview_loadable(const char *url) {
  static const char *const schemes[] = {"http:", "https:", "about:", "data:", "blob:", "javascript:"};
  for (size_t i = 0; i < sizeof(schemes) / sizeof(*schemes); i++) {
    const char *a = schemes[i], *b = url;
    while (*a && *a == (*b >= 'A' && *b <= 'Z' ? *b + 32 : *b)) a++, b++;
    if (!*a) return 1;
  }
  return 0;
}

#if !defined(__APPLE__) && !defined(_WIN32)
// Android 和鸿蒙走通道，Linux 没有 WebView：MoonBit 不会调用到这里，只供链接。
void moonbow_webview_perform(const uint8_t *data, size_t size) {
  (void)data;
  (void)size;
}
#endif
