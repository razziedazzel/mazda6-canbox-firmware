package com.mazda.car;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.IBinder;
import android.os.Parcel;
import android.os.SystemClock;
import android.util.Log;

/**
 * The Mazda 6 GH center display (12 cells; the stock box showed only 11, our firmware shows all 12) through the CAN box,
 * plus the raw link to the box (sendFrame / setFrameListener). Same path as
 * Tuner/XM Player/Organic Maps: Flyaudio's car service exports ICarServiceInterface.sendDataToRemote(char[])
 * (transaction 9, no permission). Frame = FD 0F 07 <12 chars> <sum>, sum = (0F + 07 + chars) & 0xFF.
 * Characters: printable ASCII, 0xDF = degree sign, 0x1C-0x1F arrows. Protocol: docs/PROTOCOL.md of the canbox firmware.
 */
final class CenterDisplay {
    private static final String TAG = "CarDisplay";
    private static final String DESCRIPTOR = "com.flyaudio.carserviceinterface.ICarServiceInterface";
    private static final int TX_SEND = 9;
    static final int WIDTH = 12;
    static final String BLANK = "            ";
    static final char DEG = 'ß';

    private final Context ctx;
    private volatile IBinder binder;
    private boolean bound;
    private String lastSent;
    private long lastSentAt;

    /** frames FROM the box (whatever the car service passes to its listeners, e.g. FC 09 31 reports) */
    interface FrameListener { void onFrames(char[] data); }
    private static final String CB_DESCRIPTOR = "com.flyaudio.carserviceinterface.ICarDataCallback";
    private static final int TX_REGISTER = 5, TX_UNREGISTER = 6;
    private FrameListener frameListener;
    private final android.os.Binder callback = new android.os.Binder() {
        @Override protected boolean onTransact(int code, Parcel data, Parcel reply, int flags) throws android.os.RemoteException {
            if (code == 1) {
                data.enforceInterface(CB_DESCRIPTOR);
                char[] d = data.createCharArray();
                FrameListener l = frameListener;
                if (l != null && d != null) l.onFrames(d);
                if (reply != null) reply.writeNoException();
                return true;
            }
            if (code == INTERFACE_TRANSACTION) { reply.writeString(CB_DESCRIPTOR); return true; }
            return super.onTransact(code, data, reply, flags);
        }
    };

    private final ServiceConnection conn = new ServiceConnection() {
        public void onServiceConnected(ComponentName n, IBinder b) {
            binder = b; lastSent = null; Log.i(TAG, "car service connected");
            if (frameListener != null) listen(b, TX_REGISTER);
        }
        public void onServiceDisconnected(ComponentName n) { binder = null; }
    };

    /** start receiving box frames (registers now if connected, else on connect) */
    void setFrameListener(FrameListener l) {
        frameListener = l;
        IBinder b = binder;
        if (b != null) listen(b, TX_REGISTER);
    }

    private void listen(IBinder b, int tx) {
        Parcel d = Parcel.obtain(), r = Parcel.obtain();
        try {
            d.writeInterfaceToken(DESCRIPTOR);
            d.writeStrongBinder(callback);
            b.transact(tx, d, r, 0);
            r.readException();
            Log.i(TAG, tx == TX_REGISTER ? "listening to the box" : "stopped listening to the box");
        } catch (Exception e) {
            Log.w(TAG, "listener " + tx + " failed: " + e.getMessage());
        } finally { d.recycle(); r.recycle(); }
    }

    /** send any frame to the box (FD ... from the radio side); false if the car service is not bound yet */
    boolean sendFrame(char[] f) {
        IBinder b = binder;
        if (b == null) { bind(); return false; }
        Parcel d = Parcel.obtain(), r = Parcel.obtain();
        try {
            d.writeInterfaceToken(DESCRIPTOR);
            d.writeCharArray(f);
            b.transact(TX_SEND, d, r, 0);
            r.readException();
            return true;
        } catch (Exception e) {
            Log.w(TAG, "sendFrame failed: " + e.getMessage());
            return false;
        } finally { d.recycle(); r.recycle(); }
    }

    /** Raise frame: HDR LEN CMD data.. SUM, LEN = bytes after HDR incl. LEN and SUM, SUM = (LEN + CMD + data) & 0xFF */
    static char[] build(int hdr, int cmd, int[] data) {
        char[] f = new char[data.length + 4];
        int len = data.length + 3, sum = len + cmd;
        f[0] = (char) hdr; f[1] = (char) len; f[2] = (char) cmd;
        for (int i = 0; i < data.length; i++) { f[3 + i] = (char) (data[i] & 0xFF); sum += data[i] & 0xFF; }
        f[f.length - 1] = (char) (sum & 0xFF);
        return f;
    }

    CenterDisplay(Context c) { ctx = c; bind(); }

    void bind() {
        if (bound) return;
        Intent i = new Intent("flyaudio.intent.action.CAR_DATA_SERVICE").setPackage("com.flyaudio.carservice");
        try { bound = ctx.bindService(i, conn, Context.BIND_AUTO_CREATE); } catch (Exception e) { bound = false; }
        if (!bound) Log.i(TAG, "no Flyaudio car service on this device");
    }

    void close() {
        IBinder b = binder;
        if (b != null && frameListener != null) listen(b, TX_UNREGISTER);
        if (bound) try { ctx.unbindService(conn); } catch (Exception ignored) { }
        bound = false;
    }

    /** forget what we sent, so the next send() writes even if the text is the same (someone else wrote since) */
    void invalidate() { lastSent = null; }

    String last() { return lastSent; }

    /** writes text unless it is what we sent less than `refreshMs` ago */
    boolean send(String text, long refreshMs) {
        String t = text.length() > WIDTH ? text.substring(0, WIDTH) : text;
        long now = SystemClock.elapsedRealtime();
        if (t.equals(lastSent) && now - lastSentAt < refreshMs) return true;
        IBinder b = binder;
        if (b == null) { bind(); return false; }
        Parcel d = Parcel.obtain(), r = Parcel.obtain();
        try {
            d.writeInterfaceToken(DESCRIPTOR);
            d.writeCharArray(frame(t));
            b.transact(TX_SEND, d, r, 0);
            r.readException();
            lastSent = t; lastSentAt = now;
            return true;
        } catch (Exception e) {
            Log.w(TAG, "send failed: " + e.getMessage());
            return false;
        } finally { d.recycle(); r.recycle(); }
    }

    static char[] frame(String text) {
        StringBuilder sb = new StringBuilder(text);
        while (sb.length() < WIDTH) sb.append(' ');
        char[] f = new char[16];
        f[0] = 0xFD; f[1] = 0x0F; f[2] = 0x07;
        int sum = 0x0F + 0x07;
        for (int i = 0; i < WIDTH; i++) { int b = sb.charAt(i) & 0xFF; f[3 + i] = (char) b; sum += b; }
        f[15] = (char) (sum & 0xFF);
        return f;
    }
}
