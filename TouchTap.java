package com.hvrshim;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.BatteryManager;
import android.os.Binder;
import android.os.IBinder;
import android.os.Parcel;
import android.os.RemoteException;
import android.view.MotionEvent;

// Counts the fingers on the phone while it is the controller, and sees a swipe to the left. Huawei's phone data has one button for the screen and
// says nothing about a second finger, so this listens to its touch service as Huawei's own code does.
public final class TouchTap extends Binder implements ServiceConnection {
    private static final String SERVICE = "com.huawei.vrhandle.vrtouch.IVrTouchManager";
    private static final String LISTENER = "com.huawei.vrhandle.vrtouch.IInputEventListener";

    public static volatile int fingers;  // most at once since the first went down
    public static volatile boolean swipedLeft;  // one finger went left and is still down
    private static final float SWIPE = 150;  // px of the phone's screen, about 1 cm
    private float downX, downY;
    private static Context app;

    // The phone's battery in percent, -1 before start. Its model in SteamVR shows it.
    public static int battery() {
        return app == null ? -1 : app.getSystemService(BatteryManager.class)
                .getIntProperty(BatteryManager.BATTERY_PROPERTY_CAPACITY);
    }

    public static void start(Context context) {
        app = context.getApplicationContext();
        Intent intent = new Intent("com.huawei.vr.action.ACTION_VR_PHONE_CONTROLLER").setPackage("com.huawei.vrlauncherx");
        // Not the activity, which Steam Link may close right away.
        app.bindService(intent, new TouchTap(), Context.BIND_AUTO_CREATE);
    }

    @Override
    public void onServiceConnected(ComponentName name, IBinder service) {
        Parcel data = Parcel.obtain(), reply = Parcel.obtain();
        try {
            data.writeInterfaceToken(SERVICE);
            data.writeStrongBinder(this);
            service.transact(1 /* registerPhoneEventListener */, data, reply, 0);
            reply.readException();
        } catch (RemoteException | RuntimeException e) {
            android.util.Log.e("HvrShim", "touch listener not registered", e);
        } finally {
            data.recycle();
            reply.recycle();
        }
    }

    @Override
    public void onServiceDisconnected(ComponentName name) {
    }

    @Override
    protected boolean onTransact(int code, Parcel data, Parcel reply, int flags) throws RemoteException {
        if (code < 1 || code > 4) return super.onTransact(code, data, reply, flags);
        data.enforceInterface(LISTENER);
        if (code == 1 /* onPointerEvent */ && data.readInt() != 0) {
            MotionEvent e = MotionEvent.CREATOR.createFromParcel(data);
            int n = e.getPointerCount();
            fingers = e.getActionMasked() == MotionEvent.ACTION_DOWN ? n : Math.max(fingers, n);
            int action = e.getActionMasked();
            if (action == MotionEvent.ACTION_DOWN) {
                downX = e.getX();
                downY = e.getY();
            }
            if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) {
                swipedLeft = false;
            } else if (action == MotionEvent.ACTION_MOVE && fingers == 1) {
                float left = downX - e.getX();
                if (left > SWIPE && left > 2 * Math.abs(e.getY() - downY)) swipedLeft = true;
            }
            e.recycle();
        }
        if (reply != null) reply.writeNoException();
        return true;
    }
}
