# Super Mario Galaxy (All-Stars program 3)

The [collection profile](../010049900F546000/README.md) includes this AArch32 program in its Mac app. Updates 1.1.3 (v327680) and 1.1.4 (v393216) use the same SDK 9.5.1 modules and run through the ARM32 bridge with Vulkan on Metal. Use `--program 3 --platform mac-app` for a standalone build.

The launcher passes the language and two volume values. The standalone profile supplies the same defaults. The game shares the collection save path when launched from the menu.

Both updates capture the same 3,076 Vulkan shader keys. Metal translates 3,074. Two geometry shaders are skipped and the host reports their use.
