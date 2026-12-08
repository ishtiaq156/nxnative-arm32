# Super Mario Galaxy (All-Stars program 3)

The [collection profile](../010049900F546000/README.md) includes this AArch32 program in its Mac app. Update 1.1.3 (v327680) uses SDK 9.5.1 and runs through the ARM32 bridge with Vulkan on Metal. Use `--program 3 --platform mac-app` for a standalone build.

The launcher passes the language and two volume values. The standalone profile supplies the same defaults. The game shares the collection save path when launched from the menu.

The Vulkan capture lists 3,076 shaders. Metal translates 3,074. Two geometry shaders are skipped and the host reports their use.
