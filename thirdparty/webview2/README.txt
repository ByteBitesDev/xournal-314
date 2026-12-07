Microsoft Edge WebView2 SDK 1.0.4370.26 (NuGet package Microsoft.Web.WebView2), see LICENSE.txt.
Only WebView2.h and the x64 WebView2Loader.dll are kept. The loader is loaded at runtime (LoadLibrary),
so MinGW never links an MSVC import library. Used by src/core/control/web/WebViewHost.cpp.
