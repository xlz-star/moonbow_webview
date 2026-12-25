// 只给出 C 文件的编译参数。系统库由 moonbow-plugin.json 声明，mb 在链接时加上。
const mobile = ["IOS", "ANDROID", "OHOS"].filter((name) => process.env[`GPUI_MBT_${name}`] === "1");
const apple = mobile.length === 0 ? process.platform === "darwin" : mobile[0] === "IOS";
const windows = mobile.length === 0 && process.platform === "win32";

console.log(JSON.stringify({
  vars: {
    // moon 把这些参数放在源文件之后，-x 对它不起作用，-ObjC 可以。
    WEBVIEW_FLAGS: apple ? "-ObjC -fobjc-arc" : windows ? "/utf-8 /std:c11" : "",
  },
}));
