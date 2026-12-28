# Moonbow WebView

在 Moonbow 应用里显示网页，用各平台系统自带的 WebView。0.2.x 需要 [Moonbow](https://github.com/xlz-star/moonbow) 0.14.x 和 CLI 0.13.0 以上，框架 0.13.x 请用 0.1.x。

| 平台 | 实现 |
|---|---|
| iOS、macOS | WKWebView |
| Android | 系统 WebView |
| 鸿蒙 | ArkWeb |
| Windows | WebView2，需要系统装有 WebView2 运行时（Windows 11 自带） |
| Linux、Web | 不支持，收到 `Unavailable` 事件 |

## 安装

```sh
moon add xlz-star/moonbow_webview
mb plugins
```

`mb plugins` 会更新 `moonbow.plugins.lock`，连同依赖改动一起提交。Android 的联网权限自动加上。鸿蒙要在 `module.json5` 的 `requestPermissions` 里声明 `ohos.permission.INTERNET`，`mb create` 建的工程已经有了。

## 显示网页

```moonbit nocheck
///|
struct Help {
  web : @webview.WebView
}

///|
fn Help::new(cx : @ui.Context[Help]) -> Help {
  let web = @webview.WebView::new_in(cx, (_, _, _, cx) => cx.notify())
  web.load_url("https://example.com/help")
  { web, }
}

///|
impl @ui.Render for Help with fn render(self, _, _) {
  @ui.div()
  .size_full()
  .flex_col()
  .child(@ui.div().p(12.0).child(self.web.title()))
  .child(self.web.view().flex_1().w_full().rounded(12.0).overflow_hidden())
  .into_any()
}
```

- `new_in` 建立的网页跟着实体释放。用 `WebView::new` 建立的要自己调用 `dispose`。
- `view` 只决定网页显示在哪里。元素不再绘制时网页照常存在，再次绘制时滚动位置、输入的内容都还在。
- `title`、`url`、`progress`、`can_go_back` 等随时可读，变化时收到 `StateChanged`。
- 显示应用自带的页面：`web.load_html(@assets.load_text("help.html").unwrap_or(""))`。
- `http://` 网址在 iOS、macOS 和 Android 上默认被系统拦截，要在 Info.plist、AndroidManifest 里放行。

## 和网页互相调用

```moonbit nocheck
///|
let web = @webview.WebView::new_in(
  cx,
  (this, web, event, cx) => {
    match event {
      Message(channel="app", text~) => this.received(text, cx)
      LoadFailed(message~, ..) => this.show_error(message, cx)
      Crashed => web.reload()
      _ => cx.notify()
    }
  },
  options=@webview.Options::new(channels=["app"]),
)

///|
web.run_javascript("document.title", reply=result => println(result))
```

网页里用 `window.app.postMessage('文字')` 发消息，要传结构化数据时用 `JSON.stringify`。

**安全**：`channels` 里的名字对主页面打开的任何网站都有效，Android 和鸿蒙上内嵌的 iframe 也能用。只打开自己的网站，或者用下面的 `on_navigate` 限制网址，不要直接执行收到的内容。

## 拦截跳转

```moonbit nocheck
///|
on_navigate=(_, request, _) => {
  if request.url.has_prefix("https://example.com/") {
    Allow
  } else {
    Block
  }
}
```

网页想打开新地址时调用：点链接、脚本跳转、服务器重定向、`window.open` 和 `target="_blank"`（都在当前页打开）。以下情况不会问：

- 应用自己调用的 `load_url`、`load_html`、`reload`、`go_back`、`go_forward`；
- iframe 里的跳转；
- Android 和鸿蒙上用 POST 提交的表单，系统不提供拦截的机会。

给了 `on_navigate` 之后，Android 和鸿蒙会先取消跳转，问过再重新打开，所以每次跳转多一点延迟。

## Cookie

```moonbit nocheck
///|
@webview.set_cookie(
  app,
  "https://example.com/",
  @webview.Cookie::new("token", token, secure=true, http_only=true),
  done=ok => if ok { web.load_url("https://example.com/") },
)
```

`cookies` 读出打开某个网址时会带上的 Cookie，包括脚本读不到的。`clear_data` 清掉所有网页的 Cookie、缓存和本地存储，退出登录时用。应用里的网页共用一份数据。

## 各平台的差别

| | iOS、macOS | Android | 鸿蒙 | Windows |
|---|---|---|---|---|
| `run_javascript` 抛出异常时 | `Exception` | `Null` | `Null` | `Exception` |
| `load_html` 的 `base_url` | 支持 | 支持 | 支持 | 不支持 |
| 加载进度 | 连续 | 连续 | 连续 | 0、50、100 |
| `background` | macOS 上只影响滚动到头时露出的部分 | 支持 | 支持 | 只分透明和不透明 |

- 网页的提示框、输入框和选文件用系统界面，不用另外处理。
- 没有做：下载文件、视频全屏、网页使用摄像头和麦克风、HTTP 认证。
- Windows 的网页数据放在应用的缓存目录下的 `WebView2`。应用旁边有 `WebView2Loader.dll` 时用它启动，没有时直接找系统里的运行时。
- 界面里半透明的内容盖在网页上时，露出的是界面的背景，不是网页，这是 Moonbow 内嵌原生视图共有的限制。

## 测试

```moonbit nocheck
///|
@webview.mock(page => {
  page.on_script(_ => Ok(Json::string("标题")))
  page.emit(Finished(url="https://example.com/"))
})
```

之后建立的网页都换成替身，不加载真的内容。`MockPage` 能看到应用打开过的网址，也能发事件、问跳转的决定。测试结束时调用 `unmock`。

## 示例

`example/` 是一个小浏览器，在那里运行 `mb run`。`mb run --define WEBVIEW_CHECK=1` 启动后自动检查加载、脚本、拦截、历史、错误、Cookie 和崩溃恢复，需要联网。

## 许可

Apache-2.0。`third_party/webview2/WebView2.h` 来自 Microsoft.Web.WebView2，许可见同目录的 `LICENSE.txt`。
