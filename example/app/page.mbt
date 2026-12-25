///|
/// 内置的测试页，不联网也能用。
let page_html : String =
  #|<!doctype html><html><head><meta charset="utf-8"><title>内置页</title>
  #|<meta name="viewport" content="width=device-width,initial-scale=1">
  #|<style>body{font:16px -apple-system,sans-serif;margin:0;padding:16px;background:#fffbeb;color:#1c1917;line-height:1.6}
  #|button,input,a.b{font:inherit;padding:8px 12px;margin:0 6px 10px 0;display:inline-block}</style></head><body>
  #|<h2 style="margin:0 0 8px">这是网页</h2>
  #|<p>点击次数 <b id="n">0</b></p>
  #|<button onclick="n.textContent=++window.count;app.postMessage('点击 '+window.count)">点我</button>
  #|<button onclick="alert('网页的提示框')">alert</button>
  #|<button onclick="app.postMessage('confirm '+confirm('要继续吗？'))">confirm</button>
  #|<button onclick="app.postMessage('prompt '+prompt('你的名字','小明'))">prompt</button><br>
  #|<input id="text" placeholder="在网页里打字"><br>
  #|<input id="file" type="file" multiple onchange="app.postMessage('文件 '+[...this.files].map(f=>f.name+' '+f.size).join('，'))"><br>
  #|<a class="b" href="https://example.com/">普通链接</a>
  #|<a class="b" id="blank" target="_blank" href="https://example.org/">新窗口链接</a>
  #|<a class="b" href="tel:10086">电话</a>
  #|<p id="tall" style="height:1200px">下面是一段空白，用来滚动。</p>
  #|<script>window.count=0;app.postMessage('ready')</script></body></html>
