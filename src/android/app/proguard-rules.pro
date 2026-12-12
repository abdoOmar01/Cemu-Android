-dontobfuscate

# Classes and methods in the app are looked up from native code through JNI
# (FindClass/GetMethodID/GetFieldID), which R8 cannot see. Keep them intact.
-keep class info.cemu.cemu.** { *; }
-keepclasseswithmembernames,includedescriptorclasses class * {
    native <methods>;
}
