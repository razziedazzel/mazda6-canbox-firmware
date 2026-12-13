package com.mazda.car;

import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.content.pm.ResolveInfo;
import android.media.AudioManager;
import android.media.session.MediaController;
import android.media.session.MediaSessionManager;
import android.media.session.PlaybackState;
import android.os.Handler;
import android.os.SystemClock;
import android.util.Log;
import android.view.KeyEvent;

import java.util.List;
import java.util.Locale;

/**
 * Our CAN box (canbox-fw, firmware 0.4+) seen from the radio. Everything the box does beyond the stock box:
 *
 *  FROM the box (via the Flyaudio car service listener; frames FC 09 31 TYPE P0..P4 SUM):
 *    01 engine  rpm x4 (hi, lo), coolant +40 °C, speed raw, flags (b0 reverse, b1 reverse valid)   every 1 s
 *    02 tires   psi x5 for wheel units 1-4, P4 = fresh mask        03 tires  °C +50, P4 = fresh mask
 *    04 status  fw major, minor, flags (01 CAN rx, 02 engine live, 04 TPMS on, 08 ladder fault, 10 welcome on),
 *               ladder ADC hi, lo                                                                       every 10 s
 *    05 key     01 = Mute held >= 0.8 s (the box then sends no mute) -> radio screen off
 *  and the stock key frame FC 04 12 11 = MODE (also the radio's own flyaudio.intent.action.MEDIA_SOURCE).
 *
 *  TO the box (FD 31 ..., our own commands; the stock radio never sends them):
 *    01 DUR t0..t11   overlay text for DUR x 100 ms over whatever the radio shows; it comes back by itself
 *    03 ON [t0..t11]  welcome at power-on on/off (+ text), stored in the box, used from the next power-on
 *
 * Owner's rules (2026-12-13): factory-style text ("VOL 18", radio scale 0-30), only for changes the driver makes;
 * MODE shows the NEXT source for 3 s (each press within 3 s steps on), then switches, audio only;
 * holding Mute turns the big screen off (the radio's own feature: a tap wakes it, so do reverse and calls).
 */
final class Box {
    static final String TAG = "MazdaBox";

    // MODE order (owner, 2026-12-13): SiriusXM -> Spotube -> Podcasts -> Tuner
    static final String[] SRC_PKG = {"com.personal.xmplayer", "org.spotube.spotube", "com.mazda.podcasts", "com.mazda.wave"};
    static final String[] SRC_NAME = {"SiriusXM", "Spotube", "Podcasts", "Tuner"};
    static final long MODE_WAIT_MS = 3000, VOL_SHOW_MS = 2000, QUIET_AFTER_WAKE_MS = 15000;

    // ---- what the box reports (read by the UI) ----
    static volatile long lastFrameAt, statusAt, engineAt, tiresAt;   // SystemClock.elapsedRealtime, 0 = never
    static volatile int fwMajor = -1, fwMinor, flags, ladder;
    static volatile double rpm = Double.NaN, coolantC = Double.NaN;
    static volatile int reverse = -1;                                // -1 unknown
    static volatile String lastEvent = "";

    final Context ctx;
    final Handler h;
    final CenterDisplay link;
    final SharedPreferences p;
    final AudioManager am;
    final CarService car;

    long quietUntil;            // no VOL popups until (start-up / wake: the radio sets its default volume)
    long ownVolumeUntil;        // we changed the volume ourselves (reverse duck)
    long lastMode;
    int modePick = -1;          // source shown in the MODE preview, -1 = no preview running
    int lastStarted = -1;       // the source we last switched to (when no media session tells us)

    Box(CarService car, CenterDisplay link) {
        this.car = car;
        this.ctx = car;
        this.link = link;
        this.h = car.h;
        this.p = car.p;
        this.am = car.am;
        quietUntil = SystemClock.elapsedRealtime() + QUIET_AFTER_WAKE_MS;
        link.setFrameListener(new CenterDisplay.FrameListener() {
            public void onFrames(final char[] d) { h.post(new Runnable() { public void run() { frames(d); } }); }
        });
        IntentFilter f = new IntentFilter();
        f.addAction("android.media.VOLUME_CHANGED_ACTION");
        f.addAction("flyaudio.intent.action.MEDIA_SOURCE");
        f.addAction("flyaudio.intent.action.ACC_ON");
        f.addAction("flyaudio.intent.action.SYSTEM_OUT_SLEEP");
        ctx.registerReceiver(rx, f);
    }

    void close() {
        try { ctx.unregisterReceiver(rx); } catch (Exception ignored) { }
        h.removeCallbacks(modeCommit);
    }

    boolean volPopup() { return p.getBoolean("box_vol_popup", true); }
    boolean modeOn() { return p.getBoolean("box_mode", true); }
    boolean muteScreenOff() { return p.getBoolean("box_mute_screen", true); }

    static boolean alive() { return lastFrameAt > 0 && SystemClock.elapsedRealtime() - lastFrameAt < 25000; }
    static boolean engineLive() { return engineAt > 0 && SystemClock.elapsedRealtime() - engineAt < 3000; }
    static boolean welcomeOn() { return (flags & 0x10) != 0; }

    /** the radio's own volume change (the reverse duck): no popup for it */
    void ownVolumeChange() { ownVolumeUntil = SystemClock.elapsedRealtime() + 1500; }

    final BroadcastReceiver rx = new BroadcastReceiver() {
        public void onReceive(Context c, Intent i) {
            String a = i.getAction();
            if ("android.media.VOLUME_CHANGED_ACTION".equals(a)) {
                if (i.getIntExtra("android.media.EXTRA_VOLUME_STREAM_TYPE", -1) != AudioManager.STREAM_MUSIC) return;
                int v = i.getIntExtra("android.media.EXTRA_VOLUME_STREAM_VALUE", -1);
                int pv = i.getIntExtra("android.media.EXTRA_PREV_VOLUME_STREAM_VALUE", -1);
                if (v >= 0 && v != pv) volume(v);
            } else if ("flyaudio.intent.action.MEDIA_SOURCE".equals(a)) {
                mode("broadcast");
            } else {                                     // ignition on / out of sleep: the radio resets its volume
                quietUntil = SystemClock.elapsedRealtime() + QUIET_AFTER_WAKE_MS;
                Log.i(TAG, a + ": no VOL popups for 15 s");
            }
        }
    };

    // ---------------- frames from the box ----------------
    void frames(char[] d) {
        long now = SystemClock.elapsedRealtime();
        if (lastFrameAt == 0 || now - lastFrameAt > 20000) {   // the box (re)appeared = it just powered up with the radio
            quietUntil = Math.max(quietUntil, now + 10000);
            Log.i(TAG, "box frames arriving");
        }
        lastFrameAt = now;
        for (int i = 0; i + 4 <= d.length; ) {
            int hdr = d[i] & 0xFF, len = d[i + 1] & 0xFF;
            if ((hdr != 0xFC && hdr != 0xFD) || len < 3 || i + len + 1 > d.length) { i++; continue; }
            int sum = 0;
            for (int k = 1; k < len; k++) sum += d[i + k] & 0xFF;
            if ((sum & 0xFF) != (d[i + len] & 0xFF)) { i++; continue; }
            if (hdr == 0xFC) frame(d[i + 2] & 0xFF, d, i + 3, len - 3, now);
            i += len + 1;
        }
    }

    private void frame(int cmd, char[] d, int o, int n, long now) {
        if (cmd == 0x12 && n >= 1 && (d[o] & 0xFF) == 0x11) { mode("key"); return; }
        if (cmd != 0x31 || n < 6) return;
        int type = d[o] & 0xFF;
        int[] q = new int[5];
        for (int k = 0; k < 5; k++) q[k] = d[o + 1 + k] & 0xFF;
        switch (type) {
            case 0x01:
                engineAt = now;
                rpm = ((q[0] << 8) | q[1]) / 4.0;
                coolantC = q[2] - 40;
                int r = (q[4] & 0x02) != 0 ? (q[4] & 0x01) : -1;
                if (r != reverse) { reverse = r; if (r >= 0 && !car.live()) car.reverse(r == 1); }   // PCAN data wins when live
                break;
            case 0x02:
                for (int k = 0; k < 4; k++) if ((q[4] & (1 << k)) != 0) {
                    TiresView.asleep[k] = q[k] == 0;
                    TiresView.psi[k] = q[k] == 0 ? Double.NaN : q[k] / 5.0;
                }
                tiresAt = now;
                TiresView.readAt = System.currentTimeMillis();
                TiresView.note = "";
                break;
            case 0x03:
                for (int k = 0; k < 4; k++) if ((q[4] & (1 << k)) != 0) TiresView.tempC[k] = q[k] == 0 ? Double.NaN : q[k] - 50;
                break;
            case 0x04:
                statusAt = now;
                fwMajor = q[0]; fwMinor = q[1]; flags = q[2]; ladder = (q[3] << 8) | q[4];
                break;
            case 0x05:
                if (q[0] == 0x01) muteHeld();
                break;
            default:
                break;
        }
    }

    // ---------------- volume popup ----------------
    void volume(int v) {
        long now = SystemClock.elapsedRealtime();
        if (!volPopup() || now < quietUntil || now < ownVolumeUntil) return;
        if (modePick >= 0) return;                        // the MODE preview owns the popup line
        overlay(String.format(Locale.US, "VOL %d", v), VOL_SHOW_MS);
    }

    // ---------------- MODE: preview, then switch ----------------
    void mode(String how) {
        long now = SystemClock.elapsedRealtime();
        if (now - lastMode < 400) return;                 // the key frame and the radio's broadcast for one press
        lastMode = now;
        if (!modeOn()) return;
        modePick = modePick < 0 ? (current() + 1) % SRC_PKG.length : (modePick + 1) % SRC_PKG.length;
        lastEvent = "MODE -> " + SRC_NAME[modePick];
        Log.i(TAG, "MODE (" + how + "): preview " + SRC_NAME[modePick]);
        overlay(SRC_NAME[modePick], MODE_WAIT_MS + 500);  // a little longer than the wait: no flash before the switch
        h.removeCallbacks(modeCommit);
        h.postDelayed(modeCommit, MODE_WAIT_MS);
    }

    final Runnable modeCommit = new Runnable() {
        public void run() {
            int k = modePick;
            modePick = -1;
            if (k < 0) return;
            overlay("", 0);                               // let the new source's own now-playing text show
            start(k);
        }
    };

    /** index of the source playing now (media sessions), else the one we last started, else -1 */
    int current() {
        List<MediaController> l = sessions();
        if (l != null) {
            for (MediaController m : l) {
                PlaybackState s = m.getPlaybackState();
                if (s != null && s.getState() == PlaybackState.STATE_PLAYING) {
                    int k = indexOf(m.getPackageName());
                    if (k >= 0) return k;
                }
            }
        }
        return lastStarted;
    }

    static int indexOf(String pkg) { for (int i = 0; i < SRC_PKG.length; i++) if (SRC_PKG[i].equals(pkg)) return i; return -1; }

    List<MediaController> sessions() {
        try {
            MediaSessionManager msm = (MediaSessionManager) ctx.getSystemService(Context.MEDIA_SESSION_SERVICE);
            return msm.getActiveSessions(new ComponentName(ctx, MediaListener.class));
        } catch (Exception e) { return null; }       // notification access not granted (install script grants it)
    }

    /** start source k in the background (audio only). The others pause themselves: our apps give up audio focus. */
    void start(int k) {
        String pkg = SRC_PKG[k];
        lastStarted = k;
        List<MediaController> l = sessions();
        if (l != null) for (MediaController m : l) {
            if (pkg.equals(m.getPackageName())) {
                try { m.getTransportControls().play(); Log.i(TAG, "MODE: play " + pkg + " (session)"); return; } catch (Exception ignored) { }
            }
        }
        Intent probe = new Intent(Intent.ACTION_MEDIA_BUTTON).setPackage(pkg);
        List<ResolveInfo> r = ctx.getPackageManager().queryBroadcastReceivers(probe, 0);
        if (r == null || r.isEmpty()) { Log.w(TAG, "MODE: " + pkg + " has no media button receiver"); return; }
        ComponentName cn = new ComponentName(pkg, r.get(0).activityInfo.name);
        long t = SystemClock.uptimeMillis();
        for (int action : new int[]{KeyEvent.ACTION_DOWN, KeyEvent.ACTION_UP}) {
            Intent b = new Intent(Intent.ACTION_MEDIA_BUTTON).setComponent(cn)
                    .putExtra(Intent.EXTRA_KEY_EVENT, new KeyEvent(t, t, action, KeyEvent.KEYCODE_MEDIA_PLAY, 0));
            ctx.sendBroadcast(b);
        }
        Log.i(TAG, "MODE: play " + pkg + " via " + cn.getClassName());
    }

    // ---------------- Mute held: big screen off ----------------
    void muteHeld() {
        lastEvent = "Mute held -> screen off";
        if (!muteScreenOff()) return;
        Log.i(TAG, "Mute held: screen off (tap to wake)");
        ctx.sendBroadcast(new Intent("flyaudio.intent.action.SET_SCREEN_OFF"));
    }

    // ---------------- commands to the box ----------------
    /** text over the display for ms (0 = remove the overlay now) */
    boolean overlay(String text, long ms) {
        int[] d = new int[14];
        d[0] = 0x01;
        d[1] = (int) Math.min(255, (ms + 99) / 100);
        String t = center(text);
        for (int i = 0; i < 12; i++) d[2 + i] = t.charAt(i) & 0xFF;
        return link.sendFrame(CenterDisplay.build(0xFD, 0x31, d));
    }

    /** welcome at the next power-on: on/off; the box stores it */
    boolean setWelcome(boolean on) {
        boolean ok = link.sendFrame(CenterDisplay.build(0xFD, 0x31, new int[]{0x03, on ? 1 : 0}));
        if (ok) flags = on ? flags | 0x10 : flags & ~0x10;   // shown at once; the next status frame confirms
        return ok;
    }

    static String center(String s) {
        if (s.length() >= 12) return s.substring(0, 12);
        int left = (12 - s.length()) / 2;
        StringBuilder b = new StringBuilder();
        for (int i = 0; i < left; i++) b.append(' ');
        b.append(s);
        while (b.length() < 12) b.append(' ');
        return b.toString();
    }
}
