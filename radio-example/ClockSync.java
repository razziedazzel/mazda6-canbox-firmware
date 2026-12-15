package com.mazda.car;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.os.Handler;
import android.os.SystemClock;
import android.util.Log;

import java.util.Calendar;

/**
 * Keeps the car's center-display clock on the radio's time (owner 2026-12-14).
 *
 * The display keeps its own time, ignores the radio's FD 05 85 time push, and never reports its time on CAN, so we
 * can't read it. We CAN press its buttons through the box: FD 05 06 KK 00 (40 = HOUR +1, 80 = MINUTE +1, directly;
 * 20 = CLOCK does nothing useful here and must NOT wrap the steps; minutes wrap without touching the hour; ≥ 0.6 s per press or presses get lost; re/CANBOX-NOTES.md).
 *
 * So: the owner tells us once what the car clock shows ("calibrate"); we keep "display minus UTC" (12-hour, minutes
 * mod 720) and from then on step the display to the radio's local time at key-on and after time / time-zone changes
 * (DST included). Unknowable: battery disconnects, hand-set clock → calibrate again. Display drift is corrected at
 * each sync because we step from what we last set... except we can't see drift itself: it shows as an error until the
 * owner calibrates again.
 */
final class ClockSync {
    static final String TAG = "MazdaClock";
    static final String ACTION_SYNC = "com.mazda.car.CLOCK_SYNC";            // desk: sync now
    static final String ACTION_CAL = "com.mazda.car.CLOCK_CALIBRATE";        // desk: --ei h 1-12 --ei m 0-59
    static final String ACTION_KEY = "com.mazda.car.CLOCK_KEY";              // desk: --ei k 0x20/0x40/0x80 --ei ms hold
    static final int K_CLOCK = 0x20, K_HOUR = 0x40, K_MIN = 0x80;
    static final long PRESS_MS = 200, GAP_MS = 400, STEP_MS = PRESS_MS + GAP_MS;
    static final long AFTER_KEY_ON_MS = 30000;

    private final Context ctx;
    private final Handler h;
    private final SharedPreferences p;
    private final CenterDisplay link;
    private boolean running;
    static String status = "";

    ClockSync(Context ctx, Handler h, SharedPreferences p, CenterDisplay link) {
        this.ctx = ctx; this.h = h; this.p = p; this.link = link;
        IntentFilter f = new IntentFilter();
        f.addAction(Intent.ACTION_TIME_CHANGED);
        f.addAction(Intent.ACTION_TIMEZONE_CHANGED);
        f.addAction(ACTION_SYNC);
        f.addAction(ACTION_CAL);
        f.addAction(ACTION_KEY);
        ctx.registerReceiver(rx, f);
        status = known() ? "learned" : "not set up";
        inst = this;
    }

    void close() {
        try { ctx.unregisterReceiver(rx); } catch (Exception ignored) { }
        h.removeCallbacks(syncRun);
    }

    boolean on() { return p.getBoolean("clock_sync", false); }   // owner 2026-12-14: off; he sets the car clock by hand
    boolean known() { return p.contains("clock_off_utc"); }

    final BroadcastReceiver rx = new BroadcastReceiver() {
        public void onReceive(Context c, Intent i) {
            String a = i.getAction();
            if (ACTION_KEY.equals(a)) {
                int k = i.getIntExtra("k", 0), n = i.getIntExtra("n", 1);
                Log.i(TAG, "key " + Integer.toHexString(k) + " x" + n);
                repeat(k, n);
            } else if (ACTION_CAL.equals(a)) calibrate(i.getIntExtra("h", 12), i.getIntExtra("m", 0));
            else if (ACTION_SYNC.equals(a)) later(500);
            else later(5000);                                     // radio time / zone / DST changed
        }
    };

    /** ignition on / out of sleep */
    void keyOn() { later(AFTER_KEY_ON_MS); }

    void later(long ms) {
        h.removeCallbacks(syncRun);
        h.postDelayed(syncRun, ms);
    }

    final Runnable syncRun = new Runnable() { public void run() { sync(); } };

    static int utcMin12(long ms) { return (int) ((ms / 60000L) % 720L); }

    static int localMin12(long ms) {
        Calendar c = Calendar.getInstance();
        c.setTimeInMillis(ms);
        return (c.get(Calendar.HOUR_OF_DAY) % 12) * 60 + c.get(Calendar.MINUTE);
    }

    /** the owner read the car clock: H (1-12) : M, right now */
    void calibrate(int hour12, int minute) {
        long now = System.currentTimeMillis();
        int disp = (hour12 % 12) * 60 + minute;
        int off = ((disp - utcMin12(now)) % 720 + 720) % 720;
        p.edit().putInt("clock_off_utc", off).putLong("clock_cal_at", now).apply();
        Log.i(TAG, "calibrated: car shows " + hour12 + ":" + (minute < 10 ? "0" : "") + minute + " (off " + off + ")");
        status = "learned";
        later(1500);
    }

    /** what the car clock shows now (12-hour minutes), from what we know */
    int displayNow(long now) { return (utcMin12(now) + p.getInt("clock_off_utc", 0)) % 720; }

    void sync() {
        if (running || !on() || !known()) return;
        if (!Box.alive() || Box.inBootloader()) { Log.i(TAG, "sync: box not ready, retry in 30 s"); later(30000); return; }
        long now = System.currentTimeMillis();
        // presses: CLOCK, HOUR×dh, MINUTE×dm, CLOCK. Aim so the last MINUTE press lands ~1 s after a minute starts
        // (setting the minutes usually restarts the seconds), and set the time it will be by then.
        int dh = 0, dm = 0;
        long lastMinuteAt = 0;
        for (int iter = 0; iter < 3; iter++) {
            long presses = dh + dm;                                       // until the last MINUTE press
            long earliest = now + presses * STEP_MS + 1000;
            long minuteStart = (earliest / 60000L + 1) * 60000L;          // next whole minute after that
            lastMinuteAt = minuteStart + 1000;
            int target = localMin12(lastMinuteAt);
            int disp = displayNow(lastMinuteAt);
            dh = ((target / 60 - disp / 60) % 12 + 12) % 12;
            dm = ((target % 60 - disp % 60) % 60 + 60) % 60;
        }
        if (dh == 0 && dm == 0) { status = "in sync"; Log.i(TAG, "sync: already right"); return; }
        long startAt = lastMinuteAt - (long) Math.max(0, dh + dm - 1) * STEP_MS;   // the last step lands then
        final int fdh = dh, fdm = dm;
        long wait = Math.max(0, startAt - System.currentTimeMillis());
        Log.i(TAG, "sync: +" + dh + " h +" + dm + " min, starting in " + wait / 1000 + " s");
        status = "setting +" + dh + " h +" + dm + " min";
        running = true;
        h.postDelayed(new Runnable() { public void run() { step(fdh, fdm); } }, wait);
    }

    /** HOUR presses first, then MINUTE; each KK held PRESS_MS, released, then GAP_MS. No CLOCK press: on this
     *  display HOUR/MINUTE step the time directly, and CLOCK presses around them stopped them working (2026-12-14). */
    private void step(final int hLeft, final int mLeft) {
        if (hLeft <= 0 && mLeft <= 0) { done(); return; }
        final int k = hLeft > 0 ? K_HOUR : K_MIN;
        send(k);
        h.postDelayed(new Runnable() { public void run() {
            send(0);
            h.postDelayed(new Runnable() { public void run() {
                if (k == K_HOUR) step(hLeft - 1, mLeft); else step(0, mLeft - 1);
            } }, GAP_MS);
        } }, PRESS_MS);
    }

    /** queue n presses of k (Clock tab buttons / desk), paced like the sync: PRESS_MS down, GAP_MS up */
    private int queued, queuedKey;
    void repeat(int k, int n) {
        if (running || n <= 0) return;
        if (queued > 0 && k != queuedKey) return;          // one key at a time
        boolean idle = queued == 0;
        queuedKey = k;
        queued += n;
        if (idle) pressQueued();
    }

    private void pressQueued() {
        if (queued <= 0) return;
        send(queuedKey);
        h.postDelayed(new Runnable() { public void run() {
            send(0);
            queued--;
            h.postDelayed(new Runnable() { public void run() { pressQueued(); } }, GAP_MS);
        } }, PRESS_MS);
    }

    static int pending() { return inst == null ? 0 : inst.queued; }
    static ClockSync inst;

    private void send(int k) {
        link.sendFrame(CenterDisplay.build(0xFD, 0x06, new int[]{k, 0}));
    }

    private void done() {
        running = false;
        long now = System.currentTimeMillis();
        int off = ((localMin12(now) - utcMin12(now)) % 720 + 720) % 720;  // the display now shows local time
        p.edit().putInt("clock_off_utc", off).putLong("clock_set_at", now).apply();
        status = "in sync";
        Log.i(TAG, "sync: done, car clock = radio time");
    }
}
