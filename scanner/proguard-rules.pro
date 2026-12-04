# R8 rules for the release build (proguard-android-optimize.txt + these +
# consumer rules shipped in the ARCore, AR Engine, GVR and Retrofit AARs/JARs).

-ignorewarnings
-keepattributes *Annotation*,Exceptions,InnerClasses,Signature,EnclosingMethod
-keepattributes SourceFile,LineNumberTable

# --- JNI: lib3dscanner.so ----------------------------------------------------
# Native functions are bound by name (Java_com_lvonasek_arcore3dscanner_main_JNI_*,
# Java_com_lvonasek_arcore3dscanner_vr_VRActivity_native*), so neither the classes
# nor the native methods may be renamed or removed.
-keep class com.lvonasek.arcore3dscanner.main.JNI { *; }
-keepclasseswithmembers,includedescriptorclasses class com.lvonasek.arcore3dscanner.** {
    native <methods>;
}

# --- ARCore (com.google.ar:core) -------------------------------------------
# The AAR's own proguard.txt keeps the Java<->native interface; libarcore_sdk_c.so
# (used from our C++ code) talks to the ARCore APK through these classes.
-keep class com.google.ar.core.** { *; }
-keep class com.google.vr.dynamite.client.** { *; }

# --- Huawei AR Engine (com.huawei.hms:arenginesdk) ---------------------------
# libhuawei_arengine_ndk.so / _jni.so call back into these classes via JNI.
-keep class com.huawei.hiar.** { *; }
-keep class com.huawei.arengine.** { *; }
-keep class com.huawei.remoteLoader.** { *; }
-keep class android.media.ImageAdapter { *; }
-keep class android.media.PlaneAdapter { *; }
-keep class com.hianalytics.android.** { *; }
-keep class com.huawei.updatesdk.** { *; }
-keep class com.huawei.hms.** { *; }

# --- Google VR SDK (sdk-base-1.190.0.aar, libgvr.so) -------------------------
-keep class com.google.vr.** { *; }

# --- Sketchfab upload: Retrofit 2.9 + Gson ------------------------------------
# Retrofit 2.9's bundled rules predate R8 full mode (the AGP 9 default).
-keep,allowobfuscation,allowshrinking interface retrofit2.Call
-keep,allowobfuscation,allowshrinking class retrofit2.Response
-keep interface com.lvonasek.arcore3dscanner.sketchfab.Retrofit$APIInterface { *; }
-keepclassmembers class * {
    @com.google.gson.annotations.SerializedName <fields>;
}
-keep class com.lvonasek.arcore3dscanner.sketchfab.Retrofit$* { *; }
