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
 *    06 boot    the box's bootloader (fw 0.6+): hello / update progress, see BoxUpdater
 *  and the stock key frame FC 04 12 11 = MODE (also the radio's own flyaudio.intent.action.MEDIA_SOURCE).
 *
 *  TO the box (FD 31 ..., our own commands; the stock radio never sends them):
 *    01 DUR t0..t11   overlay text for DUR x 100 ms over whatever the radio shows; it comes back by itself
 *    03 ON [t0..t11]  welcome at power-on on/off (+ text), stored in the box, used from the next power-on
 *
 * Owner's rules (2026-12-13): factory-style text ("VOL 18", radio scale 0-30), only for changes the driver makes;
 * MODE shows the NEXT source for 3 s (each press within 3 s steps on), then switches and opens that app (not while navigating);
 * MODE HELD (box fw 0.10+): cancels the chooser if it shows, otherwise goes to the home screen (option);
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
    static volatile long bootAt;                                     // last bootloader hello (box waits for an update)
    static volatile int bootReason, bootVersion, bootValidApp;
    static volatile String updateMsg = "";                           // last BoxUpdater message for the Box tab
    static final String UPDATE_DIR = "/sdcard/canbox";
    static final String UPDATE_FILE = UPDATE_DIR + "/canbox.bin";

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
        f.addAction(ACTION_UPDATE);
        f.addAction(ACTION_MODE_HOLD);
        f.addAction(ACTION_SHOW);
        f.addAction(ACTION_CMD);
        ctx.registerReceiver(rx, f);
        ctx.registerReceiver(callRx, new IntentFilter(AG_CALL_CHANGED));
        h.postDelayed(iconTick, 3000);
        clock = new ClockSync(ctx, h, p, link);
    }

    ClockSync clock;

    void close() {
        try { ctx.unregisterReceiver(rx); } catch (Exception ignored) { }
        try { ctx.unregisterReceiver(callRx); } catch (Exception ignored) { }
        h.removeCallbacks(modeCommit);
        h.removeCallbacks(iconTick);
        if (clock != null) clock.close();
    }

    // ---------------- icons on the little display (box fw 0.11+, 0x28F bits; owner mapping 2026-12-14) ----------------
    // 0x28F b0: 02 RDM, 04 RPT, 10 ST, 40 DISC IN · b4: 01 phone · b7: 20 CAT, 40 music note (see canbox-fw mazda.h).
    // Now: note = any player playing, CAT = SiriusXM playing, ST = Tuner playing FM, phone = Bluetooth call.
    // Later (needs the apps to report it): RPT/RDM (Spotube/Podcasts repeat/shuffle), DISC IN (offline episode).
    static final String AG_CALL_CHANGED = "android.bluetooth.headsetclient.profile.action.AG_CALL_CHANGED";
    static final int ICON_MASK_B0 = 0x56, ICON_MASK_B4 = 0x01, ICON_MASK_B7 = 0x60;
    static final long ICON_TICK_MS = 2000, ICON_RESEND_MS = 10000;
    final java.util.Set<Integer> calls = new java.util.HashSet<>();
    int iconB0 = -1, iconB4 = -1, iconB7 = -1;
    long iconSentAt;
    static String iconText = "";

    boolean iconsOn() { return p.getBoolean("box_icons", true); }

    final BroadcastReceiver callRx = new BroadcastReceiver() {
        public void onReceive(Context c, Intent i) {
            try {
                Object call = i.getParcelableExtra("android.bluetooth.headsetclient.extra.CALL");
                if (call == null) return;
                int id = (Integer) call.getClass().getMethod("getId").invoke(call);
                int st = (Integer) call.getClass().getMethod("getState").invoke(call);
                if (st == 7) calls.remove(id); else calls.add(id);   // 7 = CALL_STATE_TERMINATED
                Log.i(TAG, "BT call " + id + " state " + st + " -> " + calls.size() + " active");
                icons();
            } catch (Exception e) { Log.w(TAG, "call state: " + e); }
        }
    };

    final Runnable iconTick = new Runnable() {
        public void run() {
            icons();
            h.postDelayed(this, ICON_TICK_MS);
        }
    };

    void icons() {
        if (!boxCanDrawVol() || inBootloader() || fwMinor < 11 && fwMajor == 0) return;   // needs box fw 0.11+
        int b0 = 0, b4 = 0, b7 = 0;
        if (iconsOn()) {
            List<MediaController> l = sessions();
            if (l != null) for (MediaController m : l) {
                PlaybackState s = m.getPlaybackState();
                if (s == null || s.getState() != PlaybackState.STATE_PLAYING) continue;
                b7 |= 0x40;                                                   // music note
                String pkg = m.getPackageName();
                if ("com.personal.xmplayer".equals(pkg)) b7 |= 0x20;           // CAT = SiriusXM
                if ("com.mazda.wave".equals(pkg)) {
                    android.media.MediaMetadata md = m.getMetadata();
                    String t = md == null ? null : md.getString(android.media.MediaMetadata.METADATA_KEY_TITLE);
                    if (t != null && t.startsWith("FM")) b0 |= 0x10;          // ST = FM
                }
            }
            if (!calls.isEmpty()) b4 |= 0x01;                                 // phone
        }
        long now = SystemClock.elapsedRealtime();
        boolean changed = b0 != iconB0 || b4 != iconB4 || b7 != iconB7;
        if (!changed && now - iconSentAt < ICON_RESEND_MS) return;   // resend now and then: the box forgets at power-off
        boolean ok = link.sendFrame(CenterDisplay.build(0xFD, 0x31, new int[]{0x05, 3, 0, b0, ICON_MASK_B0}))
                & link.sendFrame(CenterDisplay.build(0xFD, 0x31, new int[]{0x05, 3, 4, b4, ICON_MASK_B4}))
                & link.sendFrame(CenterDisplay.build(0xFD, 0x31, new int[]{0x05, 3, 7, b7, ICON_MASK_B7}));
        if (!ok) return;
        iconB0 = b0; iconB4 = b4; iconB7 = b7; iconSentAt = now;
        String t = ((b7 & 0x40) != 0 ? "note " : "") + ((b7 & 0x20) != 0 ? "CAT " : "") + ((b0 & 0x10) != 0 ? "ST " : "")
                + ((b4 & 0x01) != 0 ? "phone " : "");
        iconText = t.trim();
        if (changed) Log.i(TAG, "icons: " + (iconText.isEmpty() ? "none" : iconText));
    }

    boolean volPopup() { return p.getBoolean("box_vol_popup", true); }
    /** owner 2026-12-14: "VOL ▲" / "VOL ▼" straight from the wheel key (fast, no number) instead of "VOL 18" */
    boolean volArrows() { return p.getBoolean("box_vol_arrows", true); }
    boolean modeOn() { return p.getBoolean("box_mode", true); }
    boolean modeHoldHome() { return p.getBoolean("box_mode_hold_home", true); }
    boolean muteScreenOff() { return p.getBoolean("box_mute_screen", true); }

    static boolean alive() { return lastFrameAt > 0 && SystemClock.elapsedRealtime() - lastFrameAt < 25000; }
    static boolean engineLive() { return engineAt > 0 && SystemClock.elapsedRealtime() - engineAt < 3000; }
    static boolean welcomeOn() { return (flags & 0x10) != 0; }
    /** box fw 0.9+: can draw "VOL ▲/▼" itself, straight from the wheel key */
    static boolean boxCanDrawVol() { return fwMajor > 0 || fwMinor >= 9; }
    static boolean boxDrawsVol() { return boxCanDrawVol() && (flags & 0x40) != 0; }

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
            } else if (ACTION_UPDATE.equals(a)) {
                String file = i.getStringExtra("file");
                Log.i(TAG, "update requested by broadcast: " + startUpdate(file == null ? UPDATE_FILE : file));
            } else if (ACTION_CMD.equals(a)) {
                String hx = i.getStringExtra("hex");
                if (hx == null || hx.isEmpty() || hx.length() % 2 != 0 || hx.length() > 40) return;
                int[] d = new int[hx.length() / 2];
                for (int k = 0; k < d.length; k++) d[k] = Integer.parseInt(hx.substring(2 * k, 2 * k + 2), 16);
                link.sendFrame(CenterDisplay.build(0xFD, 0x31, d));
            } else if (ACTION_SHOW.equals(a)) {
                String hx = i.getStringExtra("hex");
                if (hx == null || hx.length() != 24) return;
                int[] d = new int[14];
                d[0] = 0x01;
                d[1] = (int) Math.min(255, (i.getIntExtra("ms", 3000) + 99) / 100);
                for (int k = 0; k < 12; k++) d[2 + k] = Integer.parseInt(hx.substring(2 * k, 2 * k + 2), 16);
                link.sendFrame(CenterDisplay.build(0xFD, 0x31, d));
            } else if (ACTION_MODE_HOLD.equals(a)) {        // desk test: same as holding MODE
                modeHeld("broadcast");
            } else if ("flyaudio.intent.action.MEDIA_SOURCE".equals(a)) {
                mode("broadcast");
            } else {                                     // ignition on / out of sleep: the radio resets its volume
                quietUntil = SystemClock.elapsedRealtime() + QUIET_AFTER_WAKE_MS;
                Log.i(TAG, a + ": no VOL popups for 15 s");
                if (clock != null) clock.keyOn();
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
        if (cmd == 0x12 && n >= 1 && ((d[o] & 0xFF) == 0x14 || (d[o] & 0xFF) == 0x15)) { volKey((d[o] & 0xFF) == 0x14); return; }
        if (cmd != 0x31 || n < 6) return;
        int type = d[o] & 0xFF;
        int[] q = new int[5];
        for (int k = 0; k < 5; k++) q[k] = d[o + 1 + k] & 0xFF;
        BoxUpdater u = BoxUpdater.running;
        if (u != null) u.onBoxFrame(type, q);
        switch (type) {
            case 0x06:
                if (q[0] == 0x01) {
                    if (bootAt == 0 || now - bootAt > 5000) Log.i(TAG, "box bootloader v" + q[1] + " waiting, reason " + q[2] + ", valid app " + q[3]);
                    bootAt = now; bootVersion = q[1]; bootReason = q[2]; bootValidApp = q[3];
                }
                break;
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
                int was = fwMajor < 0 ? -1 : fwMajor * 256 + fwMinor;
                fwMajor = q[0]; fwMinor = q[1]; flags = q[2]; ladder = (q[3] << 8) | q[4];
                if (was != fwMajor * 256 + fwMinor) announceFw();
                syncBoxVol();
                break;
            case 0x05:
                if (q[0] == 0x01) muteHeld();
                else if (q[0] == 0x02) modeHeld("key");
                break;
            default:
                break;
        }
    }

    // ---------------- volume popup ----------------
    /** wheel Vol+/Vol- key frame from the box: shown at once (arrows mode), no wait for Android's volume broadcast */
    void volKey(boolean up) {
        if (!volPopup() || !volArrows() || modePick >= 0) return;
        if (boxDrawsVol()) return;                        // box 0.9+ already drew it (~1 ms after the press)
        boolean glyphs = fwMajor > 0 || fwMinor >= 5;    // box fw 0.4 blanks 0x1C-0x1F: use the solid triangles there
        char arrow = up ? (glyphs ? (char) 0x1E : (char) 0xED) : (glyphs ? (char) 0x1F : (char) 0xEE);
        overlay("VOL " + arrow, VOL_SHOW_MS);
        Log.i(TAG, "VOL " + (up ? "up" : "down") + " popup sent (key)");
    }

    void volume(int v) {
        long now = SystemClock.elapsedRealtime();
        if (volArrows() && now - lastFrameAt < 25000) return;  // arrows come from the key frames (box alive)
        if (!volPopup() || now < quietUntil || now < ownVolumeUntil) return;
        if (modePick >= 0) return;                        // the MODE preview owns the popup line
        overlay(String.format(Locale.US, "VOL %d", v), VOL_SHOW_MS);
        Log.i(TAG, "VOL " + v + " popup sent");           // timing: compare with the key frame (logcat -v time)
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

    /** MODE held (box fw 0.10+, report 05 02): chooser showing → cancel it; else → home screen (option) */
    void modeHeld(String how) {
        if (modePick >= 0) {
            h.removeCallbacks(modeCommit);
            Log.i(TAG, "MODE held (" + how + "): chooser canceled (" + SRC_NAME[modePick] + " not started)");
            modePick = -1;
            lastEvent = "MODE held -> canceled";
            overlay("Cancel", 1000);                      // then the current text comes back by itself
            return;
        }
        if (!modeHoldHome()) return;
        try {
            Intent i = new Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_HOME)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            ctx.startActivity(i);
            lastEvent = "MODE held -> home";
            Log.i(TAG, "MODE held (" + how + "): home screen");
        } catch (Exception e) { Log.w(TAG, "MODE held: can't go home: " + e); }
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
        MediaSessionManager msm = (MediaSessionManager) ctx.getSystemService(Context.MEDIA_SESSION_SERVICE);
        try {   // privileged (priv-app + MEDIA_CONTENT_CONTROL): works on the low-RAM radio
            return msm.getActiveSessions(null);
        } catch (Exception ignored) { }
        try {   // notification listener route (normal phones; disabled on low-RAM devices)
            return msm.getActiveSessions(new ComponentName(ctx, MediaListener.class));
        } catch (Exception e) {
            if (!sessionsWarned) { sessionsWarned = true; Log.w(TAG, "MODE: can't list media sessions (" + e + ")"); }
            return null;
        }
    }
    private boolean sessionsWarned;

    /** start source k in the background (audio only). The others pause themselves: our apps give up audio focus. */
    void start(int k) {
        String pkg = SRC_PKG[k];
        lastStarted = k;
        foreground(pkg);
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

    /** MODE (owner 2026-12-14): bring the picked app to the screen, EXCEPT while navigating (the map stays). */
    void foreground(String pkg) {
        CarService svc = CarService.instance;
        if (svc != null && svc.navActive()) { Log.i(TAG, "MODE: navigating, " + pkg + " stays in the background"); return; }
        try {
            Intent i = ctx.getPackageManager().getLaunchIntentForPackage(pkg);
            if (i == null) return;
            i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_RESET_TASK_IF_NEEDED);
            ctx.startActivity(i);   // brings the existing task forward (launcher intent), or opens the app
            Log.i(TAG, "MODE: " + pkg + " to the foreground");
        } catch (Exception e) { Log.w(TAG, "MODE: can't open " + pkg + ": " + e); }
    }

    /**
     * Tell the display apps which box firmware runs (sticky: an app that starts later still gets it at once).
     * Organic Maps uses it for the arrows: box fw 0.4 turns the arrow glyphs 0x1C-0x1F into spaces, so it shows
     * > < ^ v until the box reports 0.5+ (owner 2026-12-13: reflash on a later bench day). Extra "fw" = major*256+minor.
     */
    void announceFw() {
        Log.i(TAG, "box firmware " + fwMajor + "." + fwMinor + " -> com.mazda.canbox.FW");
        try {
            ctx.sendStickyBroadcast(new Intent("com.mazda.canbox.FW").putExtra("fw", fwMajor * 256 + fwMinor));
        } catch (Throwable e) { Log.w(TAG, "fw broadcast failed: " + e); }
    }

    // ---------------- firmware update over the UART (box fw 0.6+ with our bootloader) ----------------
    static final String ACTION_UPDATE = "com.mazda.car.BOX_UPDATE";
    static final String ACTION_MODE_HOLD = "com.mazda.car.MODE_HOLD";   // desk test of a MODE hold
    /** desk demo: --es hex <24 hex digits = 12 display bytes> --ei ms <time>; shown as an overlay, exactly as given */
    static final String ACTION_SHOW = "com.mazda.car.SHOW";
    /** desk test: --es hex <FD 31 command bytes after 0x31>, e.g. "0502030101" = icon-scan bit override */
    static final String ACTION_CMD = "com.mazda.car.BOXCMD";
    static boolean inBootloader() { return bootAt > 0 && SystemClock.elapsedRealtime() - bootAt < 3000; }
    static boolean canUpdate() { return (flags & 0x20) != 0 || inBootloader(); }
    static String bootWhy(int r) {
        switch (r) { case 1: return "update requested"; case 2: return "no valid firmware"; case 3: return "firmware kept crashing";
            case 4: return "MODE held at power-on"; default: return "reason " + r; }
    }

    /** starts the update in the background; returns a message for the user */
    String startUpdate(String path) {
        if (BoxUpdater.running != null) return "An update is already running";
        if (car.moving()) return "Only while stopped";
        java.io.File f = new java.io.File(path);
        String canon;
        try { canon = f.getCanonicalPath(); } catch (Exception e) { return "Bad file: " + path; }
        if (!canon.startsWith("/storage/emulated/0/canbox/") && !canon.startsWith("/sdcard/canbox/")
            && !canon.startsWith("/data/local/tmp/")) return "The file must be in " + UPDATE_DIR + " or /data/local/tmp";
        if (!canUpdate()) return "This box firmware can't be updated over the radio (needs 0.6+ with the bootloader)";
        byte[] img;
        try { img = BoxUpdater.load(f); } catch (Exception e) { return "Not a box firmware file: " + e.getMessage(); }
        BoxUpdater u = new BoxUpdater(img, new BoxUpdater.Link() {
            public boolean send(char[] fr) { return link.sendFrame(fr); }
        }, new BoxUpdater.Listener() {
            public void progress(final String m, int pct, boolean fin, boolean ok) {
                updateMsg = m;
                Log.i(TAG, "update: " + (pct >= 0 ? pct + "% " : "") + m);
                if (fin) h.post(new Runnable() { public void run() {
                    android.widget.Toast.makeText(ctx, m, android.widget.Toast.LENGTH_LONG).show(); } });
            }
        });
        BoxUpdater.running = u;           // before the thread starts, so box frames reach it at once
        Thread t = new Thread(u, "box-update");
        t.start();
        String m = "Updating the box from " + f.getName() + " (" + img.length + " bytes)";
        updateMsg = m;
        return m;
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

    /** the box draws the volume arrows when "Volume on the display" AND "Volume as arrows" are on (box stores it) */
    void syncBoxVol() {
        if (!boxCanDrawVol() || inBootloader()) return;
        boolean want = volPopup() && volArrows();
        if (want == ((flags & 0x40) != 0)) return;
        if (link.sendFrame(CenterDisplay.build(0xFD, 0x31, new int[]{0x04, want ? 1 : 0}))) {
            flags = want ? flags | 0x40 : flags & ~0x40;
            Log.i(TAG, "box volume arrows " + (want ? "on" : "off"));
        }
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
