# Keep native JNI entrypoints intact
-keepclasseswithmembers class org.zapexy.core.nativebridge.NativeDisplayEngine {
    native <methods>;
}
