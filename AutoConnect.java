package com.hvrshim;

import android.app.Activity;
import android.app.Application;
import android.os.Bundle;

// Lets native code find out when the connection page appears, and tap it, without any system
// permission: both calls only touch objects this app already owns.
public final class AutoConnect implements Application.ActivityLifecycleCallbacks, Runnable {
    public native void created(Activity activity);
    public native void run();

    public void onActivityCreated(Activity a, Bundle b) { created(a); }
    public void onActivityStarted(Activity a) {}
    public void onActivityResumed(Activity a) {}
    public void onActivityPaused(Activity a) {}
    public void onActivityStopped(Activity a) {}
    public void onActivitySaveInstanceState(Activity a, Bundle b) {}
    public void onActivityDestroyed(Activity a) {}
}
