///|
test "命令和事件的编码" {
  let fields = [
    "html", "12", "", "引号\"、换行\n、空字符\u0000和😀",
  ]
  assert_eq(unpack(pack(fields)), fields)
  assert_eq(pack(["ab", ""]), b"\x02\x00\x00\x00ab\x00\x00\x00\x00")
  assert_eq(unpack(b""), [])
}

///|
test "Set-Cookie 的写法" {
  let cookie = Cookie::new(
    "token",
    "a1",
    domain="example.com",
    path="/app",
    secure=true,
    http_only=true,
    max_age=3600L,
  )
  assert_eq(
    cookie.header(),
    "token=a1; Path=/app; Domain=example.com; Max-Age=3600; Secure; HttpOnly",
  )
  assert_eq(Cookie::new("a", "b").header(), "a=b; Path=/")
}

///|
test "消息用的名字要是标识符" {
  let names = ["app", "_a1", "$", "", "1a", "a-b", "a'];alert(1)//", "中文"]
  assert_eq(names.filter(is_identifier), ["app", "_a1", "$"])
}

///|
test "底色的写法" {
  assert_eq(hex(@scene.rgb(0xFFFBEBU)), "fffffbeb")
  assert_eq(hex(@scene.rgb(0x000A0FU).opacity(0.0)), "00000a0f")
}
