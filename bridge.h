#ifndef MOONBOW_WEBVIEW_BRIDGE_H
#define MOONBOW_WEBVIEW_BRIDGE_H

// MoonBit 和原生代码之间的消息。每条消息是一串文字，在 C 里每个字段编码成 4 字节小端长度加
// UTF-8；Android 和鸿蒙用通道传同样的一串文字。
//
// 命令：[名字, 网页编号, 参数…]
//   create   js debug asks background user_agent data_dir 名字…    background 是 AARRGGBB 或空
//   url      网址 头 值 头 值…
//   html     内容 base_url
//   reload | stop | back | forward | dispose
//   script   调用编号 源码
//   decide   token 0|1                       答复 navigate
//   cookie_set  调用编号 网址 Set-Cookie 名字 值 域 路径 secure http_only max_age    网页编号是 0
//   cookie_get  调用编号 网址                                                         同上
//   clear       调用编号                                                              同上
//
// 事件：[名字, 网页编号, 参数…]
//   start 网址 | finish 网址 | fail 网址 错误码 说明 | http 网址 状态
//   state 网址 标题 进度 能后退 能前进 加载中
//   message 名字 文字
//   navigate token 网址                      要求用 decide 答复；Windows 不用它，见 moonbow_webview_ask
//   crash | unavailable 原因
//   reply    结果…                           编号是调用编号
//     script      1 JSON | 0 异常说明 | 空（网页不可用）
//     cookie_set  1 | 0
//     cookie_get  1 名字 值 名字 值…
//     clear       1

#include <stddef.h>
#include <stdint.h>

typedef struct {
  const char *text;
  size_t size;
} moonbow_webview_field;

// 平台实现，只在主线程上调用。
void moonbow_webview_perform(const uint8_t *data, size_t size);

// 取出下一个字段，没有了返回 0。
int moonbow_webview_next(const uint8_t **data, size_t *size, moonbow_webview_field *field);

// 送出事件，只能在主线程上调用。不会马上进入 MoonBit。
void moonbow_webview_emit(const moonbow_webview_field *fields, int count);

// 当场问 MoonBit 能不能打开 `url`。只能在系统消息循环的回调里调用。
int moonbow_webview_ask(int32_t page, const char *url);

// 不交给应用时也能由 WebView 自己打开的地址。
int moonbow_webview_loadable(const char *url);

#endif
