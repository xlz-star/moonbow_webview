package dev.moonbow.webview;

import android.annotation.SuppressLint;
import android.app.Activity;
import android.content.ClipData;
import android.content.Context;
import android.content.Intent;
import android.content.MutableContextWrapper;
import android.graphics.Bitmap;
import android.net.Uri;
import android.os.Handler;
import android.os.Looper;
import android.view.View;
import android.view.ViewGroup;
import android.webkit.CookieManager;
import android.webkit.JavascriptInterface;
import android.webkit.RenderProcessGoneDetail;
import android.webkit.ValueCallback;
import android.webkit.WebChromeClient;
import android.webkit.WebResourceError;
import android.webkit.WebResourceRequest;
import android.webkit.WebResourceResponse;
import android.webkit.WebSettings;
import android.webkit.WebStorage;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.FrameLayout;

import dev.gpui.GPUIMessenger;
import dev.gpui.GPUIPlatformViews;
import dev.gpui.GPUIPlugin;

import org.json.JSONObject;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.CompletableFuture;

/**
 * Android 的 WebView。命令和事件的格式见 bridge.h，经同名的消息通道收发，全部在主线程上。
 * 网页的寿命由 MoonBit 一侧决定，界面里的位置（{@link Slot}）来去时网页照常存在。
 */
public final class WebViewPlugin implements GPUIPlugin, GPUIPlugin.ActivityAware {
    private static final String NAME = "xlz-star/moonbow_webview";
    private static final List<String> LOADABLE =
            Arrays.asList("http", "https", "about", "data", "blob", "javascript");

    private final Handler main = new Handler(Looper.getMainLooper());
    private final Map<String, Page> pages = new HashMap<>();
    private GPUIMessenger messenger;
    private Context application;
    private ActivityBinding binding;

    @Override public void onAttach(Binding binding) {
        application = binding.applicationContext();
        messenger = binding.messenger();
        messenger.setMessageHandler(NAME, value -> {
            List<String> fields = new ArrayList<>();
            for (Object item : (List<?>) value) fields.add((String) item);
            perform(fields.get(0), fields.get(1), fields.subList(2, fields.size()));
            return CompletableFuture.completedFuture(null);
        });
        GPUIPlatformViews.register(NAME, (context, id, params, channel) ->
                new Slot(context, page(params.optString("page"))));
    }

    @Override public void onActivityAttached(ActivityBinding binding) {
        this.binding = binding;
        for (Page page : pages.values()) page.context.setBaseContext(binding.activity());
    }

    @Override public void onActivityDetached(boolean configurationChange) {
        binding = null;
        for (Page page : pages.values()) page.context.setBaseContext(application);
    }

    // 命令排在消息队列里，界面里的位置可能先到
    private Page page(String id) {
        return pages.computeIfAbsent(id, Page::new);
    }

    private void emit(String... fields) {
        messenger.send(NAME, new ArrayList<>(Arrays.asList(fields)));
    }

    private static String flag(boolean value) { return value ? "1" : "0"; }

    private static boolean loadable(Uri url) {
        String scheme = url.getScheme();
        return scheme != null && LOADABLE.contains(scheme.toLowerCase(Locale.ROOT));
    }

    private void perform(String name, String id, List<String> args) {
        switch (name) {
            case "cookie_set": {
                CookieManager.getInstance().setCookie(args.get(1), args.get(2), accepted -> {
                    CookieManager.getInstance().flush();
                    emit("reply", args.get(0), flag(accepted));
                });
                break;
            }
            case "cookie_get": {
                List<String> reply = new ArrayList<>(Arrays.asList("reply", args.get(0), "1"));
                String all = CookieManager.getInstance().getCookie(args.get(1));
                if (all != null) {
                    for (String item : all.split(";")) {
                        String cookie = item.trim();
                        int split = cookie.indexOf('=');
                        reply.add(split < 0 ? "" : cookie.substring(0, split));
                        reply.add(cookie.substring(split + 1));
                    }
                }
                emit(reply.toArray(new String[0]));
                break;
            }
            case "clear": {
                WebStorage.getInstance().deleteAllData();
                // 缓存只能通过网页对象清，清的是整个应用的
                WebView cleaner = new WebView(application);
                cleaner.clearCache(true);
                cleaner.destroy();
                CookieManager.getInstance().removeAllCookies(removed -> {
                    CookieManager.getInstance().flush();
                    emit("reply", args.get(0), "1");
                });
                break;
            }
            case "create":
                page(id).create(args);
                break;
            case "dispose": {
                Page page = pages.remove(id);
                if (page != null) page.dispose();
                break;
            }
            default: {
                Page page = pages.get(id);
                if (page != null && page.web != null) page.perform(name, args);
            }
        }
    }

    /** 网页在界面里的位置。 */
    private static final class Slot implements GPUIPlatformViews.PlatformView {
        private final FrameLayout view;
        private final Page page;

        Slot(Context context, Page page) {
            view = new FrameLayout(context);
            this.page = page;
            page.slot = view;
            page.show();
        }

        @Override public View view() { return view; }

        @Override public void dispose() {
            view.removeAllViews();
            if (page.slot == view) page.slot = null;
        }
    }

    private final class Page {
        final String id;
        final MutableContextWrapper context;
        WebView web;
        FrameLayout slot;
        private List<String> options;
        private boolean asks;
        private int token;
        private final Map<String, String> asked = new HashMap<>();
        /** 没有加载出来的网址。系统会显示错误页，它的开始和完成也用这个网址报告。 */
        private String failed;
        /** 正在加载的网址，和没加载完就被它顶掉的上一个。系统随后还会报告上一个加载完成。 */
        private String current, replaced;
        private boolean loading;
        /** 网页进程退出前的网址，重新建立后要自己打开。 */
        private String lost;

        Page(String id) {
            this.id = id;
            context = new MutableContextWrapper(binding != null ? binding.activity() : application);
        }

        void create(List<String> options) {
            this.options = options;
            asks = options.get(2).equals("1");
            build();
        }

        @SuppressLint("SetJavaScriptEnabled")
        private void build() {
            web = new WebView(context);
            WebSettings settings = web.getSettings();
            settings.setJavaScriptEnabled(options.get(0).equals("1"));
            settings.setDomStorageEnabled(true);
            // 和浏览器一样按页面的 viewport 排版，双指缩放时不显示加减按钮
            settings.setUseWideViewPort(true);
            settings.setLoadWithOverviewMode(true);
            settings.setBuiltInZoomControls(true);
            settings.setDisplayZoomControls(false);
            settings.setAllowFileAccess(false);
            settings.setAllowContentAccess(false);
            if (options.get(1).equals("1")) WebView.setWebContentsDebuggingEnabled(true);
            if (!options.get(3).isEmpty()) web.setBackgroundColor((int) Long.parseLong(options.get(3), 16));
            if (!options.get(4).isEmpty()) settings.setUserAgentString(options.get(4));
            for (String name : options.subList(6, options.size())) web.addJavascriptInterface(new Port(name), name);
            web.setWebViewClient(new Client());
            web.setWebChromeClient(new Chrome());
            show();
        }

        void show() {
            if (web == null || slot == null) return;
            if (web.getParent() != null) ((ViewGroup) web.getParent()).removeView(web);
            slot.addView(web, new FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        }

        void destroy() {
            if (web == null) return;
            if (web.getParent() != null) ((ViewGroup) web.getParent()).removeView(web);
            web.destroy();
            web = null;
        }

        void dispose() {
            if (web != null) web.stopLoading();
            destroy();
            slot = null;
        }

        void perform(String name, List<String> args) {
            if (name.equals("url") || name.equals("html") || name.equals("reload")) failed = null;
            switch (name) {
                case "url": {
                    Map<String, String> headers = new HashMap<>();
                    for (int i = 1; i + 1 < args.size(); i += 2) headers.put(args.get(i), args.get(i + 1));
                    lost = null;
                    web.loadUrl(args.get(0), headers);
                    break;
                }
                case "html": {
                    String base = args.get(1).isEmpty() ? null : args.get(1);
                    lost = null;
                    web.loadDataWithBaseURL(base, args.get(0), "text/html", "utf-8", base);
                    break;
                }
                case "reload":
                    if (lost == null) web.reload();
                    else web.loadUrl(lost);
                    lost = null;
                    break;
                case "stop":
                    web.stopLoading();
                    break;
                case "back":
                    web.goBack();
                    break;
                case "forward":
                    web.goForward();
                    break;
                case "decide": {
                    String url = asked.remove(args.get(0));
                    if (url == null || !args.get(1).equals("1")) break;
                    // 原来的跳转已经取消，重新打开时补上来源页
                    Map<String, String> headers = new HashMap<>();
                    String from = web.getUrl();
                    if (from != null && from.startsWith("http")) headers.put("Referer", from);
                    web.loadUrl(url, headers);
                    break;
                }
                case "script":
                    web.evaluateJavascript(args.get(1), value -> emit("reply", args.get(0), "1", value));
                    break;
                default:
            }
        }

        private void state() {
            if (web == null) return;
            String url = web.getUrl(), title = web.getTitle();
            emit("state", id, url == null ? "" : url, title == null ? "" : title,
                    String.valueOf(web.getProgress()), flag(web.canGoBack()), flag(web.canGoForward()),
                    flag(loading));
        }

        /** 网页里的 {@code window.<名字>}。系统在自己的线程上调用。 */
        private final class Port {
            private final String name;

            Port(String name) { this.name = name; }

            @JavascriptInterface public void postMessage(String text) {
                main.post(() -> emit("message", id, name, text == null ? "" : text));
            }
        }

        private final class Client extends WebViewClient {
            // 返回时就要决定，所以先取消，问过之后再重新打开。提交表单的跳转系统不经过这里
            @Override public boolean shouldOverrideUrlLoading(WebView view, WebResourceRequest request) {
                Uri url = request.getUrl();
                if (!request.isForMainFrame() || !asks) return !loadable(url);
                String key = String.valueOf(++token);
                asked.put(key, url.toString());
                emit("navigate", id, key, url.toString());
                return true;
            }

            @Override public void onPageStarted(WebView view, String url, Bitmap icon) {
                if (url.equals(failed)) return;
                failed = null;
                replaced = loading && !url.equals(current) ? current : null;
                current = url;
                loading = true;
                emit("start", id, url);
                state();
            }

            @Override public void onPageFinished(WebView view, String url) {
                if (url.equals(replaced)) {
                    replaced = null;
                    return;
                }
                loading = false;
                if (url.equals(failed)) failed = null;
                else emit("finish", id, url);
                state();
            }

            @Override public void doUpdateVisitedHistory(WebView view, String url, boolean reload) { state(); }

            @Override public void onReceivedError(WebView view, WebResourceRequest request, WebResourceError error) {
                if (!request.isForMainFrame()) return;
                failed = request.getUrl().toString();
                loading = false;
                emit("fail", id, failed, String.valueOf(error.getErrorCode()),
                        String.valueOf(error.getDescription()));
            }

            @Override public void onReceivedHttpError(WebView view, WebResourceRequest request,
                    WebResourceResponse response) {
                if (request.isForMainFrame()) {
                    emit("http", id, request.getUrl().toString(), String.valueOf(response.getStatusCode()));
                }
            }

            // 进程退出后这个对象不能再用，换一个新的。不处理的话系统会结束整个应用
            @Override public boolean onRenderProcessGone(WebView view, RenderProcessGoneDetail detail) {
                if (view != web) return true;
                String url = view.getUrl();
                destroy();
                build();
                lost = url;
                loading = false;
                emit("crash", id);
                return true;
            }
        }

        private final class Chrome extends WebChromeClient {
            @Override public void onProgressChanged(WebView view, int progress) { state(); }

            @Override public void onReceivedTitle(WebView view, String title) { state(); }

            @Override public boolean onShowFileChooser(WebView view, ValueCallback<Uri[]> done, FileChooserParams params) {
                if (binding == null) return false;
                Intent intent = new Intent(Intent.ACTION_GET_CONTENT);
                intent.addCategory(Intent.CATEGORY_OPENABLE);
                List<String> types = new ArrayList<>();
                for (String type : params.getAcceptTypes()) {
                    // 扩展名（.pdf）不是系统认识的类型，这时不筛选
                    if (type.contains("/")) types.add(type.trim());
                    else if (!type.isEmpty()) types.add("*/*");
                }
                intent.setType(types.size() == 1 ? types.get(0) : "*/*");
                if (types.size() > 1 && !types.contains("*/*")) {
                    intent.putExtra(Intent.EXTRA_MIME_TYPES, types.toArray(new String[0]));
                }
                intent.putExtra(Intent.EXTRA_ALLOW_MULTIPLE, params.getMode() == FileChooserParams.MODE_OPEN_MULTIPLE);
                try {
                    binding.startActivityForResult(intent, (code, data) -> done.onReceiveValue(
                            code == Activity.RESULT_OK ? chosen(data) : null));
                } catch (RuntimeException error) {
                    // 设备上没有能选文件的应用。返回 false 之后不能再用 done
                    return false;
                }
                return true;
            }
        }
    }

    private static Uri[] chosen(Intent data) {
        if (data == null) return null;
        ClipData clip = data.getClipData();
        if (clip == null) return data.getData() == null ? null : new Uri[]{data.getData()};
        Uri[] files = new Uri[clip.getItemCount()];
        for (int i = 0; i < files.length; i++) files[i] = clip.getItemAt(i).getUri();
        return files;
    }
}
