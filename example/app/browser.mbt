///|
pub let background : @scene.Rgba = @scene.rgb(0xF5F7FFU)

///|
pub fn mount(window : @ui.Window, app : @ui.App) -> Unit {
  let root = app.new_entity(cx => Browser::new(cx))
  window.set_root(root)
  if @appinfo.constant("WEBVIEW_CHECK") is Some(_) {
    app.spawn(app => run_checks(root, app)) |> ignore
  }
}

///|
/// 一个小浏览器。
priv struct Browser {
  web : @webview.WebView
  /// 不为空时，网页想打开以它开头的网址就拦下
  mut blocked : String
  mut shown : Bool
  mut popup : Bool
  asked : Array[String]
  events : Array[@webview.Event]
  log : Array[String]
}

///|
fn Browser::new(cx : @ui.Context[Browser]) -> Browser {
  let web = @webview.WebView::new_in(
    cx,
    (this, _, event, cx) => {
      this.events.push(event)
      if !(event is StateChanged) {
        this.note(event)
      }
      cx.notify()
    },
    on_navigate=(this, request, cx) => {
      this.asked.push(request.url)
      let block = request.url.has_prefix("tel:") ||
        (this.blocked != "" && request.url.has_prefix(this.blocked))
      if block {
        this.log.push("拦下 \{request.url}")
        cx.notify()
        Block
      } else {
        Allow
      }
    },
    options=@webview.Options::new(
      channels=["app"],
      user_agent="MoonbowWebViewExample/1.0",
      background=@scene.rgb(0xFFFBEBU),
      debug=true,
    ),
  )
  web.load_html(page_html, base_url="https://example.com/builtin")
  {
    web,
    blocked: "",
    shown: true,
    popup: false,
    asked: [],
    events: [],
    log: [],
  }
}

///|
fn Browser::note(self : Browser, event : @webview.Event) -> Unit {
  self.log.push(
    match event {
      Started(url~) => "开始 \{url}"
      Finished(url~) => "完成 \{url}"
      LoadFailed(url~, code~, message~) => "失败 \{code} \{message} \{url}"
      HttpError(url~, status~) => "HTTP \{status} \{url}"
      StateChanged => ""
      Message(channel~, text~) => "\{channel}：\{text}"
      Crashed => "网页进程退出了"
      Unavailable(reason) => "不可用：\{reason}"
    },
  )
}

///|
fn button(
  id : String,
  label : String,
  enabled : Bool,
  on_press : (@ui.Window, @ui.App) -> Unit,
) -> @ui.Div {
  let base = @ui.div()
    .id(id)
    .h(40.0)
    .px(14.0)
    .flex_none()
    .flex_row()
    .items_center()
    .rounded(10.0)
    .bg(@scene.rgb(0xFFFFFFU))
    .text_size(15.0)
    .font_weight(600)
    .text_color(@scene.rgb(if enabled { 0x4945CEU } else { 0xB6BAD0U }))
    .child(label)
  if enabled {
    base.cursor_pointer().on_click((_, window, app) => on_press(window, app))
  } else {
    base
  }
}

///|
fn Browser::recent(self : Browser) -> @ui.Div {
  let box = @ui.div()
    .flex_none()
    .h(120.0)
    .w_full()
    .overflow_hidden()
    .text_size(12.0)
    .text_color(@scene.rgb(0x555D82U))
    .flex_col()
  let start = @cmp.maximum(0, self.log.length() - 7)
  for line in self.log[start:] {
    box.child(@ui.div().truncate().child(line)) |> ignore
  }
  box
}

///|
impl @ui.Render for Browser with fn render(self, _window, cx) {
  let web = self.web
  let progress = Float::from_int(web.progress()) / 100.0
  @ui.div()
  .size_full()
  .flex_col()
  .gap(8.0)
  .p(10.0)
  .bg(background)
  .child(
    @ui.div()
    .flex_row()
    .flex_none()
    .gap(6.0)
    .child(button("back", "‹", web.can_go_back(), (_, _) => web.go_back()))
    .child(
      button("forward", "›", web.can_go_forward(), (_, _) => web.go_forward()),
    )
    .child(button("reload", "刷新", true, (_, _) => web.reload()))
    .child(
      button("home", "内置页", true, (_, _) => {
        web.load_html(page_html, base_url="https://example.com/builtin")
      }),
    )
    .child(
      button(
        "toggle",
        if self.shown {
          "隐藏"
        } else {
          "显示"
        },
        true,
        cx.handler((this, _, cx) => {
          this.shown = !this.shown
          cx.notify()
        }),
      ),
    )
    .child(
      button(
        "popup",
        "弹层",
        true,
        cx.handler((this, _, cx) => {
          this.popup = !this.popup
          cx.notify()
        }),
      ),
    ),
  )
  .child(
    @ui.div()
    .flex_none()
    .text_size(13.0)
    .text_color(@scene.rgb(0x555D82U))
    .truncate()
    .child("\{web.title()}  \{web.url()}"),
  )
  .child(
    @ui.div()
    .flex_none()
    .h(3.0)
    .w_full()
    .bg(@scene.rgb(0xDFE3FFU))
    .child(@ui.div().h(3.0).w_relative(progress).bg(@scene.rgb(0x4945CEU))),
  )
  .child(
    @ui.div()
    .flex_1()
    .w_full()
    .child(
      if self.shown {
        web.view().size_full().rounded(14.0).overflow_hidden()
      } else {
        @ui.div().size_full()
      },
    )
    .child(
      if self.popup {
        @ui.div()
        .absolute()
        .top(40.0)
        .left(40.0)
        .w(200.0)
        .h(110.0)
        .p(16.0)
        .rounded(12.0)
        .bg(@scene.rgb(0x182043U))
        .text_color(@scene.rgb(0xFFFFFFU))
        .occlude()
        .child("盖在网页上的弹层")
      } else {
        @ui.div()
      },
    ),
  )
  .child(self.recent())
  .into_any()
}
