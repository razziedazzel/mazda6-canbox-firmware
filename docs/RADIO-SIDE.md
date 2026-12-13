# Talking to the box from the radio (Flyaudio / AICT Android head units)

The serial port belongs to `com.flyaudio.carservice`, but it exports a binder service that any app
can use, **no permission and no root needed**:

- bind: action `flyaudio.intent.action.CAR_DATA_SERVICE`, package `com.flyaudio.carservice`
- interface descriptor `com.flyaudio.carserviceinterface.ICarServiceInterface`

| Transaction | Method | Use |
|---|---|---|
| 9 | `sendDataToRemote(char[] frame)` | send any frame to the box (one byte per `char`) |
| 5 | `registerCarDataListener(ICarDataCallback cb)` | receive frames from the box |
| 6 | `unregisterCarDataListener(ICarDataCallback cb)` | |

The callback is `com.flyaudio.carserviceinterface.ICarDataCallback`, transaction 1,
`onDataAvailable(char[] data)`. One call can carry more than one frame (e.g. a key press and its release):
walk the buffer by `LEN`. You don't need the AIDL files: a plain `android.os.Binder` subclass that
handles transaction 1 works (see `radio-example/CenterDisplay.java`).

## Handy stock broadcasts (all handled by the radio's own services)
| Intent action | Effect |
|---|---|
| `flyaudio.intent.action.SET_SCREEN_OFF` | backlight off through the radio's MCU + a black window; a tap, the reverse camera or a phone call wakes it. Refused while reversing, asleep or with ignition off. |
| `flyaudio.intent.action.SET_SCREEN_ON` | wake it again |
| `flyaudio.intent.action.MEDIA_SOURCE` | sent by the radio when the box reports MODE (`FC 04 12 11`) |
| `flyaudio.intent.action.ACC_ON`, `…SYSTEM_OUT_SLEEP` | ignition on / out of sleep (the radio resets its default volume then) |

## Volume
It's plain Android `STREAM_MUSIC`, 0-30 on these units (`dumpsys audio`). Listen for
`android.media.VOLUME_CHANGED_ACTION` (extras `android.media.EXTRA_VOLUME_STREAM_TYPE`,
`…_VALUE`, `…_PREV_VALUE`).

## The example app
`radio-example/` holds the box part of the author's "Car" app:
- `CenterDisplay.java`: binding, sending text and frames, receiving frames (binder by hand).
- `Box.java`: decodes the `FC 09 31` reports, shows `VOL 18` for 2 s on a volume change (not for the
  start-up reset), handles MODE (shows the next source for 3 s, each press steps on, then starts it via
  its media session or a media-button PLAY), turns the screen off on a held Mute, and switches the welcome.
- `MediaListener.java`: an empty notification listener, needed to see other apps' media sessions. Grant it with
  `adb shell settings put secure enabled_notification_listeners <pkg>/<pkg>.MediaListener`.

It won't build on its own (it's part of a bigger app); copy what you need.
