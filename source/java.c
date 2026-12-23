#include <falso_jni/FalsoJNI.h>
#include <falso_jni/FalsoJNI_Impl.h>
#include <falso_jni/FalsoJNI_Logger.h>
#include "audio.h"
#include "fusion.h"
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/apputil.h>
#include <psp2/system_param.h>

/*
 * JNI Methods
*/

static char g_activity_object[64];
static char g_asset_manager_object[64];
static char g_social_manager_object[64];
static char g_device_id[33];
static char g_uuid_object[64];
static char g_uuid_string[40];
static uint32_t g_uuid_counter;
static char g_dummy_object[64];
// FalsoJNI does not tell a method which object it was called on.  The game calls
// toString() right after obtaining the object, on the same thread.
static volatile int g_tostring_currency;
static char g_local_notifications_object[64];
static char g_hashmap_object[64];
static char g_criteria_object[64];
static char g_build_model[] = "PlayStation Vita";
static char g_build_release[] = "4.4.2";
static char g_build_manufacturer[] = "Sony";

static jobject Globals_getActivity(jmethodID id, va_list args) {
	(void)id;
	(void)args;
	return (jobject)g_activity_object;
}

static jobject Globals_getPathToFileCacheDirectory(jmethodID id, va_list args) {
	(void)id;
	(void)args;
	return (jobject)jni->NewStringUTF(&jni, DATA_PATH "save/");
}

static jobject Activity_getAssets(jmethodID id, va_list args) {
	(void)id;
	(void)args;
	return (jobject)g_asset_manager_object;
}

static jobject Localization_systemLocale(jmethodID id, va_list args) {
	(void)id;
	(void)args;
	// Java code returns Locale.getDefault().getLanguage() for the configured
	// Android API level.  The game's options.lua supports English and Japanese;
	// source/vita/vita.lua adds Simplified Chinese.
	int lang = SCE_SYSTEM_PARAM_LANG_ENGLISH_US;
	sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_LANG, &lang);
	return (jobject)jni->NewStringUTF(&jni, lang == SCE_SYSTEM_PARAM_LANG_JAPANESE ? "ja" : "en");
}

static jobject SocialManagerWrapper_create(jmethodID id, va_list args) {
	(void)id;
	(void)args; // the native handle is a long; offline manager has no state
	return (jobject)g_social_manager_object;
}

static void offline_void(jmethodID id, va_list args) {
	(void)id;
	(void)args;
}

static jint SocialManagerWrapper_numOfServices(jmethodID id, va_list args) {
	(void)id;
	(void)args;
	return 0;
}

static jboolean offline_false(jmethodID id, va_list args) {
	(void)id;
	(void)args;
	return JNI_FALSE;
}

static jobject SocialManagerWrapper_serviceNames(jmethodID id, va_list args) {
	(void)id;
	(void)args;
	return (jobject)jni->NewObjectArray(&jni, 0, NULL, NULL);
}

static jint Globals_getAPILevel(jmethodID id, va_list args) {
	(void)id;
	(void)args;
	return 19; // keep in sync with Build.VERSION.SDK_INT field below
}

static const char *profile_device_id(void) {
	if (g_device_id[0]) return g_device_id;
	FILE *f = fopen(DATA_PATH "save/device_id", "r");
	if (f) {
		if (fgets(g_device_id, sizeof(g_device_id), f)) {
			size_t n = strlen(g_device_id);
			while (n && (g_device_id[n - 1] == '\n' || g_device_id[n - 1] == '\r'))
				g_device_id[--n] = '\0';
		}
		fclose(f);
	}
	if (strlen(g_device_id) < 8) {
		uint64_t mixed = (uint64_t)sceKernelGetSystemTimeWide();
		mixed ^= (uint64_t)(uintptr_t)&g_device_id << 17;
		mixed ^= mixed >> 33;
		mixed *= UINT64_C(0xff51afd7ed558ccd);
		mixed ^= mixed >> 33;
		snprintf(g_device_id, sizeof(g_device_id), "%016llx", (unsigned long long)mixed);
		f = fopen(DATA_PATH "save/device_id", "w");
		if (f) {
			fputs(g_device_id, f);
			fclose(f);
		}
	}
	return g_device_id;
}

static jobject DeviceIDCreator_getUniqueId(jmethodID id, va_list args) {
	(void)id;
	(void)args;
	return (jobject)jni->NewStringUTF(&jni, profile_device_id());
}

static void make_uuid_string(void) {
	uint64_t a = (uint64_t)sceKernelGetSystemTimeWide() ^ ((uint64_t)++g_uuid_counter << 32);
	uint64_t b = a * UINT64_C(6364136223846793005) + 1442695040888963407ULL;
	snprintf(g_uuid_string, sizeof(g_uuid_string),
	         "%08x-%04x-%04x-%04x-%08x%08x",
	         (unsigned)(a >> 32), (unsigned)((a >> 16) & 0xffff),
	         (unsigned)((a & 0x0fff) | 0x4000),
	         (unsigned)(((b >> 48) & 0x0fff) | 0x8000),
	         (unsigned)(b >> 32), (unsigned)b);
}

static jobject UUID_randomUUID(jmethodID id, va_list args) {
	(void)id;
	(void)args;
	make_uuid_string();
	g_tostring_currency = 0;
	return (jobject)g_uuid_object;
}

static jobject UUID_toString(jmethodID id, va_list args) {
	(void)id;
	(void)args;
	if (g_tostring_currency) {
		g_tostring_currency = 0;
		return (jobject)jni->NewStringUTF(&jni, "USD");
	}
	if (!g_uuid_string[0]) make_uuid_string();
	return (jobject)jni->NewStringUTF(&jni, g_uuid_string);
}

static jobject LocalNotifications_ctor(jmethodID id, va_list args) {
	(void)id;
	(void)args;
	return (jobject)g_local_notifications_object;
}

static jint return_960(jmethodID id, va_list args) { (void)id; (void)args; return 960; }
static jint return_544(jmethodID id, va_list args) { (void)id; (void)args; return 544; }
static jint return_240(jmethodID id, va_list args) { (void)id; (void)args; return 240; }
static jint return_2(jmethodID id, va_list args) { (void)id; (void)args; return 2; }
static jint return_8000000(jmethodID id, va_list args) { (void)id; (void)args; return 8000000; }
static jobject Utils_networkType(jmethodID id, va_list args) {
	(void)id; (void)args;
	return (jobject)jni->NewStringUTF(&jni, "");
}
static jobject empty_jstring(jmethodID id, va_list args) {
	(void)id; (void)args;
	return (jobject)jni->NewStringUTF(&jni, "");
}
static jobject HashMap_ctor(jmethodID id, va_list args) {
	(void)id; (void)args;
	return (jobject)g_hashmap_object;
}
static jobject map_null_object(jmethodID id, va_list args) {
	(void)id; (void)args;
	return NULL;
}
static jobject Criteria_ctor(jmethodID id, va_list args) {
	(void)id; (void)args;
	return (jobject)g_criteria_object;
}

// AudioOutput(long mixer, int rate, int channels, int bits, int bufferBytes)
static jobject AudioOutput_ctor(jmethodID id, va_list args) {
	(void)id;
	jlong mixer = va_arg(args, jlong);
	int rate = va_arg(args, jint);
	int channels = va_arg(args, jint);
	int bits = va_arg(args, jint);
	audio_configure(mixer, rate, channels, bits);
	return (jobject)fusion_audio_object();
}
static jboolean AudioOutput_startOutput(jmethodID id, va_list args) {
	(void)id; (void)args;
	return audio_start() ? JNI_TRUE : JNI_FALSE;
}
static void AudioOutput_stopOutput(jmethodID id, va_list args) {
	(void)id; (void)args;
	audio_stop();
}

static jobject dummy_object(jmethodID id, va_list args) {
	(void)id; (void)args;
	return (jobject)g_dummy_object;
}
static jobject Currency_getInstance(jmethodID id, va_list args) {
	(void)id; (void)args;
	g_tostring_currency = 1;
	return (jobject)g_dummy_object;
}
static jobject ApplicationVersion_get(jmethodID id, va_list args) {
	(void)id; (void)args;
	return (jobject)jni->NewStringUTF(&jni, "2.2.14");
}
static jobject device_locale(jmethodID id, va_list args) {
	(void)id; (void)args;
	return (jobject)jni->NewStringUTF(&jni, "en_US");
}
static jobject package_name(jmethodID id, va_list args) {
	(void)id; (void)args;
	return (jobject)jni->NewStringUTF(&jni, "com.rovio.angrybirdsspace.ads");
}
static jint return_0(jmethodID id, va_list args) { (void)id; (void)args; return 0; }
static jlong return_0L(jmethodID id, va_list args) { (void)id; (void)args; return 0; }

// SystemFontRenderer draws with Android's own fonts.  There is no equivalent
// here yet, so it yields a blank image; log it so that missing text is traceable.
// The image must be (width + 2*border) * (height + 2*border) pixels.
static int g_font_border;
static jobject SystemFont_ctor(jmethodID id, va_list args) {
	(void)id;
	(void)va_arg(args, jobject);	// font name
	int size = va_arg(args, jint);
	(void)va_arg(args, jint);	// colour
	int border = va_arg(args, jint);
	g_font_border = border > 0 ? border : 0;
	fjni_logv_warn("SystemFontRenderer(size=%d, border=%d): text will be blank", size, border);
	return (jobject)g_dummy_object;
}
static jobject SystemFont_drawString(jmethodID id, va_list args) {
	(void)id; (void)args;
	int side = 1 + 2 * g_font_border;
	jintArray a = jni->NewIntArray(&jni, side * side);
	if (a) {
		jint *p = jni->GetIntArrayElements(&jni, a, NULL);
		if (p) {
			memset(p, 0, (size_t)(side * side) * sizeof(jint));
			jni->ReleaseIntArrayElements(&jni, a, p, 0);
		}
	}
	return (jobject)a;
}
static jint return_1(jmethodID id, va_list args) { (void)id; (void)args; return 1; }

static jfloat return_0F(jmethodID id, va_list args) { (void)id; (void)args; return 0.0f; }
static jdouble return_0D(jmethodID id, va_list args) { (void)id; (void)args; return 0.0; }

NameToMethodID nameToMethodId[] = {
		{ 1, "getActivity", METHOD_TYPE_OBJECT },
		{ 2, "getPathToFileCacheDirectory", METHOD_TYPE_OBJECT },
		{ 3, "getAssets", METHOD_TYPE_OBJECT },
		{ 4, "systemLocale", METHOD_TYPE_OBJECT },
		{ 5, "createSocialManagerWrapper", METHOD_TYPE_OBJECT },
		{ 6, "destroy", METHOD_TYPE_VOID },
		{ 7, "setServiceConfiguration", METHOD_TYPE_VOID },
		{ 8, "numOfServices", METHOD_TYPE_INT },
		{ 9, "isServiceLoggedIn", METHOD_TYPE_BOOLEAN },
		{ 10, "serviceLogin", METHOD_TYPE_VOID },
		{ 11, "serviceLogout", METHOD_TYPE_VOID },
		{ 12, "getUserProfile", METHOD_TYPE_VOID },
		{ 13, "sendAppRequest", METHOD_TYPE_VOID },
		{ 14, "sendAppInviteRequest", METHOD_TYPE_VOID },
		{ 15, "share", METHOD_TYPE_VOID },
		{ 16, "getFriends", METHOD_TYPE_VOID },
		{ 17, "serviceNames", METHOD_TYPE_OBJECT },
		{ 18, "getAPILevel", METHOD_TYPE_INT },
		{ 19, "getUniqueId", METHOD_TYPE_OBJECT },
		{ 20, "randomUUID", METHOD_TYPE_OBJECT },
		{ 21, "toString", METHOD_TYPE_OBJECT },
		{ 22, "com/rovio/fusion/LocalNotificationsWrapper/<init>", METHOD_TYPE_OBJECT },
		{ 23, "setEnabled", METHOD_TYPE_VOID },
		{ 24, "getViewWidth", METHOD_TYPE_INT },
		{ 25, "getViewHeight", METHOD_TYPE_INT },
		{ 26, "getDisplayWidth", METHOD_TYPE_INT },
		{ 27, "getDisplayHeight", METHOD_TYPE_INT },
		{ 28, "getPPI", METHOD_TYPE_INT },
		{ 29, "getDisplayDensityGroup", METHOD_TYPE_INT },
		{ 30, "getDisplayConfigurationGroup", METHOD_TYPE_INT },
		{ 31, "hasSystemFeature", METHOD_TYPE_BOOLEAN },
		{ 32, "networkType", METHOD_TYPE_OBJECT },
		{ 33, "test3rdPartyAdsActivities", METHOD_TYPE_VOID },
		{ 34, "init", METHOD_TYPE_VOID },
		{ 35, "onStartSession", METHOD_TYPE_VOID },
		{ 36, "onEndSession", METHOD_TYPE_VOID },
		{ 37, "setLogEnabled", METHOD_TYPE_VOID },
		{ 38, "onEvent", METHOD_TYPE_VOID },
		{ 39, "setVersionName", METHOD_TYPE_VOID },
		{ 40, "isSessionActive", METHOD_TYPE_BOOLEAN },
		{ 41, "getSessionId", METHOD_TYPE_OBJECT },
		{ 42, "java/util/HashMap/<init>", METHOD_TYPE_OBJECT },
		{ 43, "put", METHOD_TYPE_OBJECT },
		{ 44, "get", METHOD_TYPE_OBJECT },
		{ 45, "remove", METHOD_TYPE_OBJECT },
		{ 46, "size", METHOD_TYPE_INT },
		{ 47, "containsKey", METHOD_TYPE_BOOLEAN },
		{ 48, "clear", METHOD_TYPE_VOID },
		{ 49, "android/location/Criteria/<init>", METHOD_TYPE_OBJECT },
		{ 50, "setAccuracy", METHOD_TYPE_VOID },
		{ 51, "setLocationCriteria", METHOD_TYPE_VOID },
		{ 52, "setLocation", METHOD_TYPE_VOID },
		{ 53, "clearLocation", METHOD_TYPE_VOID },
		{ 54, "setReportLocation", METHOD_TYPE_VOID },
		{ 55, "setUserId", METHOD_TYPE_VOID },
		{ 56, "addOrigin", METHOD_TYPE_VOID },
		{ 57, "addSessionProperty", METHOD_TYPE_VOID },
		{ 58, "setLogEvents", METHOD_TYPE_VOID },
		{ 59, "onPageView", METHOD_TYPE_VOID },
		{ 60, "endTimedEvent", METHOD_TYPE_VOID },
		{ 61, "setContinueSessionMillis", METHOD_TYPE_VOID },
		{ 62, "setCaptureUncaughtExceptions", METHOD_TYPE_VOID },
		{ 63, "setFlurryAgentListener", METHOD_TYPE_VOID },
		{ 64, "setLogLevel", METHOD_TYPE_VOID },
		{ 65, "setPulseEnabled", METHOD_TYPE_VOID },
		{ 66, "getAgentVersion", METHOD_TYPE_INT },
		{ 67, "getReleaseVersion", METHOD_TYPE_OBJECT },
		{ 68, "com/rovio/fusion/AudioOutput/<init>", METHOD_TYPE_OBJECT },
		{ 69, "startOutput", METHOD_TYPE_BOOLEAN },
		{ 70, "stopOutput", METHOD_TYPE_VOID },
		{ 71, "requestExclusiveAudio", METHOD_TYPE_VOID },
		{ 72, "userAgentString", METHOD_TYPE_OBJECT },
		{ 73, "getDefault", METHOD_TYPE_OBJECT },
		{ 74, "com/rovio/fusion/AlertDialogWrapper/<init>", METHOD_TYPE_OBJECT },
		{ 75, "com/rovio/rcs/IdentityLoginUI/<init>", METHOD_TYPE_OBJECT },
		{ 76, "com/rovio/rcs/ads/AdsSdk/<init>", METHOD_TYPE_OBJECT },
		{ 77, "com/rovio/rcs/ads/VideoPlayerBridge/<init>", METHOD_TYPE_OBJECT },
		{ 78, "com/rovio/rcs/ads/WebViewWrapper/<init>", METHOD_TYPE_OBJECT },
		{ 79, "com/rovio/rcs/payment/google/GooglePlayPaymentProvider/<init>", METHOD_TYPE_OBJECT },
		{ 80, "com/rovio/rcs/payment/google/Product/<init>", METHOD_TYPE_OBJECT },
		{ 81, "java/util/ArrayList/<init>", METHOD_TYPE_OBJECT },
		{ 82, "getInstance", METHOD_TYPE_OBJECT },
		{ 83, "getApplicationVersionString", METHOD_TYPE_OBJECT },
		{ 84, "deviceLocale", METHOD_TYPE_OBJECT },
		{ 85, "packageName", METHOD_TYPE_OBJECT },
		{ 86, "getLocalDateAndTime", METHOD_TYPE_OBJECT },
		{ 87, "targetSdkVersion", METHOD_TYPE_OBJECT },
		{ 88, "loadAsset", METHOD_TYPE_OBJECT },
		{ 89, "getFBAudienceNetworkBiddingToken", METHOD_TYPE_OBJECT },
		{ 90, "getAndroidId", METHOD_TYPE_OBJECT },
		{ 91, "advertisingId", METHOD_TYPE_OBJECT },
		{ 92, "getCarrierName", METHOD_TYPE_OBJECT },
		{ 93, "getInstallSource", METHOD_TYPE_OBJECT },
		{ 94, "getConnectivityManager", METHOD_TYPE_OBJECT },
		{ 95, "parse", METHOD_TYPE_OBJECT },
		{ 96, "com/rovio/fusion/SystemFontRenderer/<init>", METHOD_TYPE_OBJECT },
		{ 97, "drawString", METHOD_TYPE_OBJECT },
		{ 98, "getWidth", METHOD_TYPE_INT },
		{ 99, "getHeight", METHOD_TYPE_INT },
		{ 100, "getAscender", METHOD_TYPE_INT },
		{ 101, "getLeft", METHOD_TYPE_INT },
		{ 102, "getTop", METHOD_TYPE_INT },
		{ 103, "getLeading", METHOD_TYPE_INT },
		{ 104, "getDescender", METHOD_TYPE_INT },
		{ 105, "getCurrentContext", METHOD_TYPE_INT },
		{ 106, "createSharedContext", METHOD_TYPE_INT },
		{ 107, "notifyAfter", METHOD_TYPE_INT },
		{ 108, "getInstallTime", METHOD_TYPE_LONG },
		{ 109, "getUpdateTime", METHOD_TYPE_LONG },
		{ 110, "isSupported_Amazon", METHOD_TYPE_BOOLEAN },
		{ 111, "isSupported_GooglePlay", METHOD_TYPE_BOOLEAN },
		{ 112, "launch_GooglePlay", METHOD_TYPE_BOOLEAN },
		{ 113, "launch_Amazon", METHOD_TYPE_BOOLEAN },
		{ 114, "openProgram", METHOD_TYPE_BOOLEAN },
		{ 115, "canOpenProgram", METHOD_TYPE_BOOLEAN },
		{ 116, "canOpenEmail", METHOD_TYPE_BOOLEAN },
		{ 117, "areSettingsProvidedByThePlatform", METHOD_TYPE_BOOLEAN },
		{ 118, "areRemoteNotificationsEnabled", METHOD_TYPE_BOOLEAN },
		{ 119, "advertisingTrackingEnabled", METHOD_TYPE_BOOLEAN },
		{ 120, "queryNewPlayReferrer", METHOD_TYPE_BOOLEAN },
		{ 121, "registerThread", METHOD_TYPE_BOOLEAN },
		{ 122, "add", METHOD_TYPE_BOOLEAN },
		{ 123, "verifyPurchase", METHOD_TYPE_BOOLEAN },
		{ 124, "show", METHOD_TYPE_VOID },
		{ 125, "dismiss", METHOD_TYPE_VOID },
		{ 126, "hide", METHOD_TYPE_VOID },
		{ 127, "load", METHOD_TYPE_VOID },
		{ 128, "poke", METHOD_TYPE_VOID },
		{ 129, "run", METHOD_TYPE_VOID },
		{ 130, "destroySharedContext", METHOD_TYPE_VOID },
		{ 131, "unregisterThread", METHOD_TYPE_VOID },
		{ 132, "openURL", METHOD_TYPE_VOID },
		{ 133, "openEmail", METHOD_TYPE_VOID },
		{ 134, "clearNotificationStack", METHOD_TYPE_VOID },
		{ 135, "removeNotification", METHOD_TYPE_VOID },
		{ 136, "stop", METHOD_TYPE_VOID },
		{ 137, "enableTextInput", METHOD_TYPE_VOID },
		{ 138, "performMessageAction", METHOD_TYPE_VOID },
		{ 139, "sendReferrerIfAvailable", METHOD_TYPE_VOID },
		{ 140, "setUIMode", METHOD_TYPE_VOID },
		{ 141, "loadEndCard", METHOD_TYPE_VOID },
		{ 142, "setGeometry", METHOD_TYPE_VOID },
		{ 143, "setScale", METHOD_TYPE_VOID },
		{ 144, "setUIProperties", METHOD_TYPE_VOID },
		{ 145, "setRichMediaStandard", METHOD_TYPE_VOID },
		{ 146, "loadUrl", METHOD_TYPE_VOID },
		{ 147, "loadHtml", METHOD_TYPE_VOID },
		{ 148, "reload", METHOD_TYPE_VOID },
		{ 149, "asyncExecuteJavaScript", METHOD_TYPE_VOID },
		{ 150, "loadCatalog", METHOD_TYPE_VOID },
		{ 151, "startPurchase", METHOD_TYPE_VOID },
		{ 152, "restorePurchases", METHOD_TYPE_VOID },
		{ 153, "unregisterBroadcastReceiver", METHOD_TYPE_VOID },
		{ 154, "consumePurchase", METHOD_TYPE_VOID },
		{ 155, "log", METHOD_TYPE_VOID },
		{ 156, "logError", METHOD_TYPE_VOID },
		{ 157, "runAppThreadRunnables", METHOD_TYPE_VOID },
		{ 158, "allowSleep", METHOD_TYPE_VOID },
		{ 159, "__stub_V", METHOD_TYPE_VOID },
		{ 160, "__stub_Z", METHOD_TYPE_BOOLEAN },
		{ 161, "__stub_I", METHOD_TYPE_INT },
		{ 162, "__stub_J", METHOD_TYPE_LONG },
		{ 163, "__stub_F", METHOD_TYPE_FLOAT },
		{ 164, "__stub_D", METHOD_TYPE_DOUBLE },
		{ 165, "__stub_L", METHOD_TYPE_OBJECT },
		{ 166, "__stub_String", METHOD_TYPE_OBJECT },
};

MethodsBoolean methodsBoolean[] = {
		{ 9, offline_false },
		{ 31, offline_false },
		{ 40, offline_false },
		{ 47, offline_false },
		{ 69, AudioOutput_startOutput },
		{ 110, offline_false },
		{ 111, offline_false },
		{ 112, offline_false },
		{ 113, offline_false },
		{ 114, offline_false },
		{ 115, offline_false },
		{ 116, offline_false },
		{ 117, offline_false },
		{ 118, offline_false },
		{ 119, offline_false },
		{ 120, offline_false },
		{ 121, offline_false },
		{ 122, offline_false },
		{ 123, offline_false },
		{ 160, offline_false },
};
MethodsByte methodsByte[] = {};
MethodsChar methodsChar[] = {};
MethodsDouble methodsDouble[] = {
		{ 164, return_0D },
};
MethodsFloat methodsFloat[] = {
		{ 163, return_0F },
};
MethodsInt methodsInt[] = {
		{ 8, SocialManagerWrapper_numOfServices },
		{ 18, Globals_getAPILevel },
		{ 24, return_960 },
		{ 25, return_544 },
		{ 26, return_960 },
		{ 27, return_544 },
		{ 28, return_240 },
		{ 29, return_240 },
		{ 30, return_2 },
		{ 46, SocialManagerWrapper_numOfServices },
		{ 66, return_8000000 },
		{ 98, return_1 },
		{ 99, return_1 },
		{ 100, return_1 },
		{ 101, return_0 },
		{ 102, return_0 },
		{ 103, return_0 },
		{ 104, return_0 },
		{ 105, return_0 },
		{ 106, return_0 },
		{ 107, return_0 },
		{ 161, return_0 },
};
MethodsLong methodsLong[] = {
		{ 108, return_0L },
		{ 109, return_0L },
		{ 162, return_0L },
};
MethodsObject methodsObject[] = {
		{ 1, Globals_getActivity },
		{ 2, Globals_getPathToFileCacheDirectory },
		{ 3, Activity_getAssets },
		{ 4, Localization_systemLocale },
		{ 5, SocialManagerWrapper_create },
		{ 17, SocialManagerWrapper_serviceNames },
		{ 19, DeviceIDCreator_getUniqueId },
		{ 20, UUID_randomUUID },
		{ 21, UUID_toString },
		{ 22, LocalNotifications_ctor },
		{ 32, Utils_networkType },
		{ 41, empty_jstring },
		{ 67, empty_jstring },
		{ 42, HashMap_ctor },
		{ 43, map_null_object },
		{ 44, map_null_object },
		{ 45, map_null_object },
		{ 49, Criteria_ctor },
		{ 68, AudioOutput_ctor },
		{ 72, empty_jstring },
		{ 73, dummy_object },
		{ 74, dummy_object },
		{ 75, dummy_object },
		{ 76, dummy_object },
		{ 77, dummy_object },
		{ 78, dummy_object },
		{ 79, dummy_object },
		{ 80, dummy_object },
		{ 81, dummy_object },
		{ 82, Currency_getInstance },
		{ 83, ApplicationVersion_get },
		{ 84, device_locale },
		{ 85, package_name },
		{ 86, empty_jstring },
		{ 87, empty_jstring },
		{ 88, empty_jstring },
		{ 89, empty_jstring },
		{ 90, empty_jstring },
		{ 91, empty_jstring },
		{ 92, empty_jstring },
		{ 93, empty_jstring },
		{ 94, map_null_object },
		{ 95, map_null_object },
		{ 96, SystemFont_ctor },
		{ 97, SystemFont_drawString },
		{ 165, dummy_object },
		{ 166, empty_jstring },
};
MethodsShort methodsShort[] = {};
MethodsVoid methodsVoid[] = {
		{ 6, offline_void },
		{ 7, offline_void },
		{ 10, offline_void },
		{ 11, offline_void },
		{ 12, offline_void },
		{ 13, offline_void },
		{ 14, offline_void },
		{ 15, offline_void },
		{ 16, offline_void },
		{ 23, offline_void },
		{ 33, offline_void },
		{ 34, offline_void },
		{ 35, offline_void },
		{ 36, offline_void },
		{ 37, offline_void },
		{ 38, offline_void },
		{ 39, offline_void },
		{ 48, offline_void },
		{ 50, offline_void },
		{ 51, offline_void },
		{ 52, offline_void },
		{ 53, offline_void },
		{ 54, offline_void },
		{ 55, offline_void },
		{ 56, offline_void },
		{ 57, offline_void },
		{ 58, offline_void },
		{ 59, offline_void },
		{ 60, offline_void },
		{ 61, offline_void },
		{ 62, offline_void },
		{ 63, offline_void },
		{ 64, offline_void },
		{ 65, offline_void },
		{ 70, AudioOutput_stopOutput },
		{ 71, offline_void },
		{ 124, offline_void },
		{ 125, offline_void },
		{ 126, offline_void },
		{ 127, offline_void },
		{ 128, offline_void },
		{ 129, offline_void },
		{ 130, offline_void },
		{ 131, offline_void },
		{ 132, offline_void },
		{ 133, offline_void },
		{ 134, offline_void },
		{ 135, offline_void },
		{ 136, offline_void },
		{ 137, offline_void },
		{ 138, offline_void },
		{ 139, offline_void },
		{ 140, offline_void },
		{ 141, offline_void },
		{ 142, offline_void },
		{ 143, offline_void },
		{ 144, offline_void },
		{ 145, offline_void },
		{ 146, offline_void },
		{ 147, offline_void },
		{ 148, offline_void },
		{ 149, offline_void },
		{ 150, offline_void },
		{ 151, offline_void },
		{ 152, offline_void },
		{ 153, offline_void },
		{ 154, offline_void },
		{ 155, offline_void },
		{ 156, offline_void },
		{ 157, offline_void },
		{ 158, offline_void },
		{ 159, offline_void },
};

/*
 * JNI Fields
*/

// System-wide constant that applications sometimes request
// https://developer.android.com/reference/android/content/Context.html#WINDOW_SERVICE
char WINDOW_SERVICE[] = "window";

// System-wide constant that's often used to determine Android version
// https://developer.android.com/reference/android/os/Build.VERSION.html#SDK_INT
// Possible values: https://developer.android.com/reference/android/os/Build.VERSION_CODES
const int SDK_INT = 19; // Android 4.4 / KitKat

NameToFieldID nameToFieldId[] = {
		{ 0, "WINDOW_SERVICE", FIELD_TYPE_OBJECT }, 
		{ 1, "SDK_INT", FIELD_TYPE_INT },
		{ 2, "ACCURACY_COARSE", FIELD_TYPE_INT },
		{ 3, "MODEL", FIELD_TYPE_OBJECT },
		{ 4, "RELEASE", FIELD_TYPE_OBJECT },
		{ 5, "MANUFACTURER", FIELD_TYPE_OBJECT },
};

FieldsBoolean fieldsBoolean[] = {};
FieldsByte fieldsByte[] = {};
FieldsChar fieldsChar[] = {};
FieldsDouble fieldsDouble[] = {};
FieldsFloat fieldsFloat[] = {};
FieldsInt fieldsInt[] = {
		{ 1, SDK_INT },
		{ 2, 2 },
};
FieldsObject fieldsObject[] = {
		{ 0, WINDOW_SERVICE },
		{ 3, g_build_model },
		{ 4, g_build_release },
		{ 5, g_build_manufacturer },
};

void java_init_runtime_fields(void) {
	// JNI object-field values must be real JavaString references, not raw C
	// string addresses.  GetStaticObjectField hands this pointer straight to
	// native code, which then calls GetStringLength/GetStringUTFChars on it.
	fieldsObject[0].value = (jobject)jni->NewStringUTF(&jni, "window");
	fieldsObject[1].value = (jobject)jni->NewStringUTF(&jni, "PlayStation Vita");
	fieldsObject[2].value = (jobject)jni->NewStringUTF(&jni, "4.4.2");
	fieldsObject[3].value = (jobject)jni->NewStringUTF(&jni, "Sony");
}
FieldsLong fieldsLong[] = {};
FieldsShort fieldsShort[] = {};

__FALSOJNI_IMPL_CONTAINER_SIZES
