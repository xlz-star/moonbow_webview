///|
priv struct Browser {
  web : @webview.WebView
  events : Array[@webview.Event]
}

///|
fn Browser::new(cx : @ui.Context[Browser]) -> Browser {
  let web = @webview.WebView::new_in(
    cx,
    (this, _, event, cx) => {
      this.events.push(event)
      cx.notify()
    },
    on_navigate=(_, request, _) => {
      if request.url.has_prefix("https://example.com/") {
        Allow
      } else {
        Block
      }
    },
  )
  web.load_url("https://example.com/")
  { web, events: [], }
}

///|
/// 建立一个用替身的页面。
fn with_page(
  body : (@testing.Tester, @ui.Entity[Browser], @webview.MockPage) -> Unit raise,
) -> Unit raise {
  let created = []
  @webview.mock(page => created.push(page))
  defer @webview.unmock()
  @testing.run(t => {
    let root = t.app().new_entity(Browser::new)
    guard created is [page] else { fail("没有建立网页") }
    body(t, root, page)
  })
}

///|
test "事件交给实体，状态随时可读" {
  with_page((t, root, page) => {
    assert_eq(page.urls, ["https://example.com/"])
    page.emit(Started(url="https://example.com/"))
    page.set_state(title="首页", progress=40, loading=true)
    let state = root.read(t.app())
    assert_eq(state.events, [Started(url="https://example.com/"), StateChanged])
    assert_eq(state.web.title(), "首页")
    assert_eq(state.web.progress(), 40)
    assert_true(state.web.is_loading())
    assert_false(state.web.can_go_back())
  })
}

///|
test "跳转由应用决定" {
  with_page((_, _, page) => {
    assert_eq(page.navigate("https://example.com/next"), Allow)
    assert_eq(page.navigate("https://evil.example/"), Block)
  })
}

///|
test "脚本的结果和异常" {
  with_page((t, root, page) => {
    page.on_script(source => {
      if source == "1+1" {
        Ok(Json::number(2))
      } else {
        Err(Exception("坏了"))
      }
    })
    let web = root.read(t.app()).web
    let results = []
    web.run_javascript("1+1", reply=result => results.push(result))
    web.run_javascript("x", reply=result => results.push(result))
    t.pump()
    assert_true(results is [Ok(Number(2, ..)), Err(Exception("坏了"))])
  })
}

///|
test "释放之后没有事件，命令和脚本都不起作用" {
  with_page((t, root, page) => {
    let web = root.read(t.app()).web
    let mut replied = false
    // 还没答复就释放，不再调用
    web.run_javascript("1", reply=_ => replied = true)
    web.dispose()
    web.dispose()
    web.reload()
    page.emit(Crashed)
    t.pump()
    assert_false(replied)
    assert_eq(page.commands, ["dispose"])
    assert_eq(root.read(t.app()).events, [])
    assert_eq(page.navigate("https://example.com/"), Allow)
    let results = []
    web.run_javascript("1", reply=result => results.push(result))
    t.pump()
    assert_true(results is [Err(Unavailable)])
  })
}

///|
test "实体释放时网页一起释放" {
  with_page((t, root, page) => {
    t.app().release(root)
    t.pump()
    assert_eq(page.commands, ["dispose"])
  })
}

///|
test "不合法的 Cookie 不写入" {
  @testing.run(t => {
    let results = []
    for
      cookie in [
        @webview.Cookie::new("", "a"),
        @webview.Cookie::new("a=b", "c"),
        @webview.Cookie::new("a", "b; Domain=evil.example"),
        @webview.Cookie::new("a", "b\r\nSet-Cookie: c=d"),
        @webview.Cookie::new("a", "b", path="/; Secure"),
      ] {
      @webview.set_cookie(t.app(), "https://example.com/", cookie, done=ok => {
        results.push(ok)
      })
    }
    t.pump()
    assert_eq(results, [false, false, false, false, false])
  })
}
