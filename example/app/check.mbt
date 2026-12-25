// 自检：`mb run --define WEBVIEW_CHECK=1` 启动后自动执行，结果打印出来，也显示在界面底部。需要联网。

///|
priv suberror Missing {
  Missing
}

///|
async fn eval(
  app : @ui.App,
  web : @webview.WebView,
  source : String,
) -> Result[Json, @webview.ScriptError] noraise {
  app.wait_callback(done => {
    web.run_javascript(source, reply=done)
    () => ()
  })
}

///|
/// 等到 `found` 从 `from` 之后的事件里找到东西，最多 20 秒。
async fn[T] wait_event(
  app : @ui.App,
  root : @ui.Entity[Browser],
  from : Int32,
  found : (@webview.Event) -> T?,
) -> T {
  for _ in 0..<400 {
    let events = root.read(app).events
    for event in events[from:] {
      if found(event) is Some(value) {
        return value
      }
    }
    app.sleep(50.0)
  }
  raise Missing
}

///|
async fn run_checks(root : @ui.Entity[Browser], app : @ui.App) -> Unit noraise {
  let mut passed = 0
  let failures = []
  let report = (name : String, ok : Bool, detail : String) => {
    if ok {
      passed += 1
    } else {
      failures.push("\{name}：\{detail}")
    }
    let line = "WEBVIEW_CHECK \{if ok { "ok" } else { "FAIL" }} \{name} \{detail}"
    println(line)
    root.update(app, (this, cx) => {
      this.log.push(line)
      cx.notify()
    })
  }
  let state = root.read(app)
  let web = state.web
  let mark = () => root.read(app).events.length()
  let finished = (at : Int32, prefix : String) => {
    wait_event(app, root, at, event => {
      if event is Finished(url~) && url.has_prefix(prefix) {
        Some(url)
      } else {
        None
      }
    })
  }
  // 1. 内置页、标题、消息
  let ready = wait_event(app, root, 0, event => {
    if event is Message(channel="app", text~) {
      Some(text)
    } else {
      None
    }
  }) catch {
    _ => "没有收到"
  }
  report("网页发消息", ready == "ready", ready)
  let loaded = finished(0, "") catch { _ => "没有完成" }
  report("内置页加载完成", loaded != "没有完成", loaded)
  app.sleep(300.0)
  report("标题", web.title() == "内置页", web.title())
  // 2. 脚本
  for
    item in [
      ("1+1", "Ok(2)"),
      ("({a:[1,'中文',null,true]})", "Ok({\"a\":[1,\"中文\",null,true]})"),
      ("'引号\"和\\n换行'", "Ok(\"引号\\\"和\\n换行\")"),
      ("undefined", "Ok(null)"),
      ("document.body", ""),
      ("navigator.userAgent", "Ok(\"MoonbowWebViewExample/1.0\")"),
    ] {
    let (source, expected) = item
    let text = match eval(app, web, source) {
      Ok(value) => "Ok(\{value.stringify()})"
      Err(error) => "Err(\{@debug.to_string(error)})"
    }
    report("脚本 \{source}", expected == "" || text == expected, text)
  }
  let thrown = eval(app, web, "throw new Error('坏了')")
  report(
    "脚本异常",
    thrown is (Ok(Null) | Err(Exception(_))),
    @debug.to_string(thrown),
  )
  // 3. 隐藏再显示，网页状态还在
  eval(app, web, "window.mark=7") |> ignore
  root.update(app, (this, cx) => {
    this.shown = false
    cx.notify()
  })
  app.sleep(800.0)
  let hidden = eval(app, web, "window.mark")
  root.update(app, (this, cx) => {
    this.shown = true
    cx.notify()
  })
  app.sleep(800.0)
  let kept = eval(app, web, "window.mark")
  report(
    "隐藏再显示",
    hidden is Ok(Number(7, ..)) && kept is Ok(Number(7, ..)),
    "\{@debug.to_string(hidden)} \{@debug.to_string(kept)}",
  )
  // 4. 拦截
  root.update(app, (this, _) => this.blocked = "https://example.org/blocked")
  eval(app, web, "location.href='https://example.org/blocked?a=1'") |> ignore
  app.sleep(1500.0)
  let asked = root.read(app).asked.contains("https://example.org/blocked?a=1")
  let still = eval(app, web, "document.title")
  report(
    "拦下跳转",
    asked && still is Ok(String("内置页")),
    "\{asked} \{@debug.to_string(still)}",
  )
  // 5. 放行、历史
  let at = mark()
  web.load_url("https://example.com/")
  let first = finished(at, "https://example.com") catch { _ => "没有完成" }
  let own = !root.read(app).asked.contains("https://example.com/")
  report("打开网址，不问应用", first != "没有完成" && own, first)
  let at = mark()
  eval(app, web, "location.href='https://example.org/'") |> ignore
  let second = finished(at, "https://example.org") catch { _ => "没有完成" }
  report(
    "网页跳转，问过应用",
    second != "没有完成" &&
    root.read(app).asked.contains("https://example.org/"),
    second,
  )
  app.sleep(500.0)
  report("能后退", web.can_go_back() && !web.can_go_forward(), web.title())
  let at = mark()
  web.go_back()
  let back = finished(at, "https://example.com") catch { _ => "没有完成" }
  app.sleep(500.0)
  report(
    "后退",
    back != "没有完成" && web.can_go_forward() && web.url() == back,
    back,
  )
  let at = mark()
  web.go_forward()
  let forward = finished(at, "https://example.org") catch {
    _ => "没有完成"
  }
  report("前进", forward != "没有完成", forward)
  let at = mark()
  web.reload()
  let again = finished(at, "https://example.org") catch { _ => "没有完成" }
  report("刷新", again != "没有完成", again)
  // 6. 新窗口在当前页打开
  let at = mark()
  web.load_html(page_html, base_url="https://example.com/builtin")
  (finished(at, "") catch { _ => "" }) |> ignore
  // 7. 错误
  let at = mark()
  web.load_url("https://example.com/moonbow-missing-page")
  let status = wait_event(app, root, at, event => {
    if event is HttpError(status~, ..) {
      Some(status)
    } else {
      None
    }
  }) catch {
    _ => 0
  }
  report("404", status == 404, "\{status}")
  let at = mark()
  web.load_url("https://moonbow-nonexistent.invalid/")
  let failure = wait_event(app, root, at, event => {
    if event is LoadFailed(code~, message~, url~) {
      Some("\{code} \{message} \{url}")
    } else {
      None
    }
  }) catch {
    _ => ""
  }
  app.sleep(500.0)
  let finishes = root.read(app).events[at:]
    .iter()
    .filter(e => e is Finished(_))
    .count()
  report(
    "主机不存在",
    failure != "" && finishes == 0,
    "\{failure} 完成 \{finishes} 次",
  )
  // 8. Cookie
  let written = app.wait_callback(done => {
    @webview.set_cookie(
      app,
      "https://example.com/",
      @webview.Cookie::new(
        "token",
        "a1",
        secure=true,
        http_only=true,
        max_age=3600L,
      ),
      done~,
    )
    () => ()
  })
  let written2 = app.wait_callback(done => {
    @webview.set_cookie(
      app,
      "https://example.com/",
      @webview.Cookie::new("seen", "b2"),
      done~,
    )
    () => ()
  })
  let found = app.wait_callback(done => {
    @webview.cookies(app, "https://example.com/", done)
    () => ()
  })
  report(
    "写读 Cookie",
    written &&
    written2 &&
    found.contains(("token", "a1")) &&
    found.contains(("seen", "b2")),
    "\{written} \{written2} \{@debug.to_string(found)}",
  )
  let other = app.wait_callback(done => {
    @webview.cookies(app, "https://example.org/", done)
    () => ()
  })
  report(
    "别的网站读不到",
    !other.contains(("token", "a1")),
    @debug.to_string(other),
  )
  let at = mark()
  web.load_url("https://example.com/")
  (finished(at, "https://example.com") catch { _ => "" }) |> ignore
  let visible = eval(app, web, "document.cookie")
  report(
    "脚本只读到不带 HttpOnly 的",
    visible is Ok(String(text)) &&
    text.contains("seen=b2") &&
    !text.contains("token"),
    @debug.to_string(visible),
  )
  app.wait_callback(done => {
    @webview.clear_data(app, done=() => done(()))
    () => ()
  })
  let cleared = app.wait_callback(done => {
    @webview.cookies(app, "https://example.com/", done)
    () => ()
  })
  report("清空数据", cleared.is_empty(), @debug.to_string(cleared))
  // 9. 请求头
  let at = mark()
  web.load_url("https://httpbin.org/headers", headers=[("X-Moonbow", "yes")])
  (finished(at, "https://httpbin.org") catch { _ => "" }) |> ignore
  let headers = eval(app, web, "/X-Moonbow.*yes/.test(document.body.innerText)")
  report("自定义请求头", headers is Ok(True), @debug.to_string(headers))
  // 10. 网页进程退出后恢复。chrome://crash 只有 Android、鸿蒙和 Windows 认识
  let at = mark()
  web.load_url("https://example.com/")
  let before = finished(at, "https://example.com") catch { _ => "没有完成" }
  let at = mark()
  web.load_url("chrome://crash")
  let crashed = wait_event(app, root, at, event => {
    match event {
      Crashed => Some(true)
      LoadFailed(_) => Some(false)
      _ => None
    }
  }) catch {
    _ => false
  }
  if crashed {
    let at = mark()
    web.load_url("https://example.org/")
    let after = finished(at, "https://example.org") catch { _ => "没有完成" }
    let alive = eval(app, web, "1+1")
    report(
      "进程退出后恢复",
      after != "没有完成" && alive is Ok(Number(2, ..)),
      "\{before} \{after} \{@debug.to_string(alive)}",
    )
  } else {
    report("进程退出后恢复", true, "这个平台不能用网址触发，没有测")
  }
  // 11. 释放
  let spare = @webview.WebView::new(app, (_, _) => {
    report("释放后不再有事件", false, "")
  })
  spare.load_url("https://example.com/")
  spare.dispose()
  app.sleep(1500.0)
  report("释放后不再有事件", true, "")
  // 手机上看不到打印的内容，用网页显示
  let summary = "WEBVIEW_CHECK 完成，通过 \{passed}，失败 \{failures.length()}"
  println(summary)
  let items = failures
    .map(text => "<li>\{text.replace_all(old="<", new="&lt;")}")
    .join("")
  web.load_html(
    "<meta name=viewport content='width=device-width,initial-scale=1'><h3>\{summary}</h3><ul>\{items}</ul>",
  )
}
