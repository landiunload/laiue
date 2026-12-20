#include "rescue.h"
#include "platform/system.h"

#include <android/looper.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/timerfd.h>
#include <unistd.h>

/* Android owns the main looper. The NDK glue owns activity->instance and
 * runs android_main on another thread, which may be stuck in a driver. */
typedef struct Rescue
{
    struct Rescue *next;
    ANativeActivity *activity;
    int fd;
    void (*resume)(ANativeActivity *);
    void (*pause)(ANativeActivity *);
    void (*destroy)(ANativeActivity *);
    volatile uint32_t active;
    uint32_t observed;
    uint64_t deadline;
    jobject dialog;
    jobject quit;
    jmethodID dismiss;
    jmethodID showing;
    jmethodID checked;
} Rescue;

/* Modified only on the UI thread. android_main looks up its own counter
 * once at startup, before any frames. No per-frame locking or JNI calls. */
static Rescue *guards;
static pthread_mutex_t guardMutex = PTHREAD_MUTEX_INITIALIZER;

static Rescue *FindGuard(ANativeActivity *activity)
{
    for (Rescue *guard = guards; guard != NULL; guard = guard->next)
        if (guard->activity == activity)
            return guard;
    return NULL;
}

volatile uint32_t *AndroidRescueFrame(ANativeActivity *activity)
{
    pthread_mutex_lock(&guardMutex);
    Rescue *guard = FindGuard(activity);
    pthread_mutex_unlock(&guardMutex);
    return guard != NULL ? &guard->active : NULL;
}

static bool Failed(JNIEnv *env)
{
    if (!(*env)->ExceptionCheck(env))
        return false;
    (*env)->ExceptionClear(env);
    return true;
}

static void CloseDialog(Rescue *guard)
{
    JNIEnv *env = guard->activity->env;
    if (guard->dialog != NULL)
    {
        (*env)->CallVoidMethod(env, guard->dialog, guard->dismiss);
        Failed(env);
        (*env)->DeleteGlobalRef(env, guard->dialog);
        guard->dialog = NULL;
    }
    if (guard->quit != NULL)
    {
        (*env)->DeleteGlobalRef(env, guard->quit);
        guard->quit = NULL;
    }
}

/* NativeActivity has no application Java classes. A ToggleButton records
 * the explicit tap until the next UI tick without a Java event listener.
 * Android dismisses the negative button and Back as "Wait". */
static void ShowDialog(Rescue *guard)
{
    JNIEnv *env = guard->activity->env;
    if ((*env)->PushLocalFrame(env, 24) < 0)
    {
        Failed(env);
        return;
    }
#define REQUIRE(value)                                                                             \
    do                                                                                             \
    {                                                                                              \
        if (Failed(env) || !(value))                                                               \
            goto done;                                                                             \
    } while (0)
    jobject context = guard->activity->clazz;
    jclass button = (*env)->FindClass(env, "android/widget/ToggleButton");
    REQUIRE(button);
    jmethodID ctor = (*env)->GetMethodID(env, button, "<init>", "(Landroid/content/Context;)V");
    REQUIRE(ctor);
    jobject quit = (*env)->NewObject(env, button, ctor, context);
    REQUIRE(quit);
    /* A theme must never preselect the destructive action. */
    jmethodID reset = (*env)->GetMethodID(env, button, "setChecked", "(Z)V");
    REQUIRE(reset);
    (*env)->CallVoidMethod(env, quit, reset, JNI_FALSE);
    REQUIRE(true);
    jmethodID text = (*env)->GetMethodID(env, button, "setText", "(Ljava/lang/CharSequence;)V");
    REQUIRE(text);
    jstring label = (*env)->NewStringUTF(env, "Force quit Walk");
    REQUIRE(label);
    (*env)->CallVoidMethod(env, quit, text, label);
    REQUIRE(true);
    guard->checked = (*env)->GetMethodID(env, button, "isChecked", "()Z");
    REQUIRE(guard->checked);

    jclass type = (*env)->FindClass(env, "android/app/AlertDialog$Builder");
    REQUIRE(type);
    ctor = (*env)->GetMethodID(env, type, "<init>", "(Landroid/content/Context;)V");
    REQUIRE(ctor);
    jobject builder = (*env)->NewObject(env, type, ctor, context);
    REQUIRE(builder);
    jmethodID message = (*env)->GetMethodID(
        env, type, "setMessage", "(Ljava/lang/CharSequence;)Landroid/app/AlertDialog$Builder;");
    REQUIRE(message);
    jstring warning =
        (*env)->NewStringUTF(env, "Walk is not responding. Force quitting loses unsaved progress.");
    REQUIRE(warning);
    (*env)->CallObjectMethod(env, builder, message, warning);
    REQUIRE(true);
    jmethodID view = (*env)->GetMethodID(env, type, "setView",
                                         "(Landroid/view/View;)Landroid/app/AlertDialog$Builder;");
    REQUIRE(view);
    (*env)->CallObjectMethod(env, builder, view, quit);
    REQUIRE(true);
    jmethodID negative =
        (*env)->GetMethodID(env, type, "setNegativeButton",
                            "(Ljava/lang/CharSequence;Landroid/content/"
                            "DialogInterface$OnClickListener;)Landroid/app/AlertDialog$Builder;");
    REQUIRE(negative);
    jstring wait = (*env)->NewStringUTF(env, "Wait");
    REQUIRE(wait);
    (*env)->CallObjectMethod(env, builder, negative, wait, NULL);
    REQUIRE(true);
    jmethodID create = (*env)->GetMethodID(env, type, "create", "()Landroid/app/AlertDialog;");
    REQUIRE(create);
    jobject dialog = (*env)->CallObjectMethod(env, builder, create);
    REQUIRE(dialog);
    type = (*env)->GetObjectClass(env, dialog);
    REQUIRE(type);
    guard->dismiss = (*env)->GetMethodID(env, type, "dismiss", "()V");
    REQUIRE(guard->dismiss);
    guard->showing = (*env)->GetMethodID(env, type, "isShowing", "()Z");
    REQUIRE(guard->showing);
    jmethodID show = (*env)->GetMethodID(env, type, "show", "()V");
    REQUIRE(show);
    guard->quit = (*env)->NewGlobalRef(env, quit);
    REQUIRE(guard->quit);
    guard->dialog = (*env)->NewGlobalRef(env, dialog);
    REQUIRE(guard->dialog);
    if (PlatformAtomicLoadU32Acquire(&guard->active) == guard->observed)
        (*env)->CallVoidMethod(env, dialog, show);
    if (Failed(env) || PlatformAtomicLoadU32Acquire(&guard->active) != guard->observed)
        CloseDialog(guard);
done:
    if (guard->dialog == NULL)
        CloseDialog(guard);
    (*env)->PopLocalFrame(env, NULL);
#undef REQUIRE
}

static void ForceQuit(ANativeActivity *activity)
{
    JNIEnv *env = activity->env;
    jclass type = (*env)->GetObjectClass(env, activity->clazz);
    if (!Failed(env) && type != NULL)
    {
        jmethodID finish = (*env)->GetMethodID(env, type, "finishAndRemoveTask", "()V");
        if (!Failed(env) && finish != NULL)
            (*env)->CallVoidMethod(env, activity->clazz, finish);
    }
    /* A normal finish waits for android_main in the glue's onPause. */
    _Exit(0);
}

static int CheckFrame(int fd, int events, void *data)
{
    (void)data;
    /* removeFd may leave a final callback pending. Never pass a freed
     * pointer through the looper or act on a recycled descriptor alone. */
    Rescue *guard = guards;
    while (guard != NULL && guard->fd != fd)
        guard = guard->next;
    if (guard == NULL || !(events & ALOOPER_EVENT_INPUT))
        return 0;
    uint64_t count;
    if (read(fd, &count, sizeof(count)) != sizeof(count))
        return 1;
    const uint32_t active = PlatformAtomicLoadU32Acquire(&guard->active);
    const uint64_t now = PlatformMonotonicMilliseconds();
    if (active != guard->observed)
    {
        CloseDialog(guard);
        guard->observed = active;
        guard->deadline = now + 4000u;
    }
    else if (guard->dialog != NULL)
    {
        JNIEnv *env = guard->activity->env;
        jboolean showing = (*env)->CallBooleanMethod(env, guard->dialog, guard->showing);
        if (!Failed(env) && showing)
        {
            jboolean quit = (*env)->CallBooleanMethod(env, guard->quit, guard->checked);
            if (!Failed(env) && quit && PlatformAtomicLoadU32Acquire(&guard->active) == active)
                ForceQuit(guard->activity);
        }
        else
        {
            CloseDialog(guard);
            guard->deadline = now + 15000u;
        }
    }
    else if (active != 0u && now >= guard->deadline)
    {
        ShowDialog(guard);
        guard->deadline = now + 15000u;
    }
    return 1;
}

static void Resume(ANativeActivity *activity)
{
    Rescue *guard = FindGuard(activity);
    guard->resume(activity);
    struct itimerspec timer = {0};
    timer.it_value.tv_nsec = 200000000;
    timer.it_interval = timer.it_value;
    timerfd_settime(guard->fd, 0, &timer, NULL);
}

static void Pause(ANativeActivity *activity)
{
    Rescue *guard = FindGuard(activity);
    const struct itimerspec stopped = {0};
    timerfd_settime(guard->fd, 0, &stopped, NULL);
    CloseDialog(guard);
    guard->observed = 0u;
    guard->pause(activity);
}

static void Destroy(ANativeActivity *activity)
{
    Rescue *guard = FindGuard(activity);
    ALooper_removeFd(ALooper_forThread(), guard->fd);
    close(guard->fd);
    CloseDialog(guard);
    guard->destroy(activity); /* waits for android_main to finish using active */
    pthread_mutex_lock(&guardMutex);
    Rescue **link = &guards;
    while (*link != guard)
        link = &(*link)->next;
    *link = guard->next;
    pthread_mutex_unlock(&guardMutex);
    free(guard);
}

extern ANativeActivity_createFunc AndroidGlueOnCreate;

JNIEXPORT void ANativeActivity_onCreate(ANativeActivity *activity, void *savedState, size_t size)
{
    ALooper *looper = ALooper_forThread();
    Rescue *guard = looper != NULL ? calloc(1, sizeof(*guard)) : NULL;
    if (guard != NULL)
    {
        guard->activity = activity;
        guard->fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
        if (guard->fd < 0 || ALooper_addFd(looper, guard->fd, ALOOPER_POLL_CALLBACK,
                                           ALOOPER_EVENT_INPUT, CheckFrame, NULL) != 1)
        {
            if (guard->fd >= 0)
                close(guard->fd);
            free(guard);
            guard = NULL;
        }
        else
        {
            pthread_mutex_lock(&guardMutex);
            guard->next = guards;
            guards = guard;
            pthread_mutex_unlock(&guardMutex);
        }
    }
    AndroidGlueOnCreate(activity, savedState, size);
    if (guard != NULL)
    {
        guard->resume = activity->callbacks->onResume;
        guard->pause = activity->callbacks->onPause;
        guard->destroy = activity->callbacks->onDestroy;
        activity->callbacks->onResume = Resume;
        activity->callbacks->onPause = Pause;
        activity->callbacks->onDestroy = Destroy;
    }
}
