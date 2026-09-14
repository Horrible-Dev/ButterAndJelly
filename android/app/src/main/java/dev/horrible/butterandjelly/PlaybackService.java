// SPDX-License-Identifier: GPL-2.0-or-later
package dev.horrible.butterandjelly;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.media.AudioAttributes;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.content.pm.ServiceInfo;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.media.MediaMetadata;
import android.media.session.MediaSession;
import android.media.session.PlaybackState;
import android.os.Build;
import android.os.IBinder;

// Keeps the process alive while music plays and puts the track on the lock
// screen. Android stops a backgrounded app unless a service says otherwise.
public class PlaybackService extends Service {
    private static final String CHANNEL = "playback";
    private static final int    ID      = 1;

    // What the session sends back to the native side. Kept in step with the
    // Command enum in core/platform.h.
    private static final int PLAY = 1, PAUSE = 2, NEXT = 3, PREVIOUS = 4,
                             STOP = 5;

    private static PlaybackService running;

    private MediaSession session;
    private AudioFocusRequest focusRequest;
    private BroadcastReceiver noisy;
    private String title  = "";
    private String artist = "";
    private Bitmap cover;
    private boolean playing;

    @Override
    public IBinder onBind(Intent intent) { return null; }

    @Override
    public void onCreate() {
        super.onCreate();
        running = this;

        session = new MediaSession(this, "ButterAndJelly");
        session.setCallback(new MediaSession.Callback() {
            @Override public void onPlay()          { MainActivity.transport(PLAY); }
            @Override public void onPause()         { MainActivity.transport(PAUSE); }
            @Override public void onSkipToNext()    { MainActivity.transport(NEXT); }
            @Override public void onSkipToPrevious(){ MainActivity.transport(PREVIOUS); }
            @Override public void onStop()          { MainActivity.transport(STOP); }
            @Override public void onSeekTo(long ms)  { MainActivity.seek(ms); }
        });
        session.setActive(true);

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            NotificationChannel channel = new NotificationChannel(
                CHANNEL, "Playback", NotificationManager.IMPORTANCE_LOW);
            channel.setShowBadge(false);
            getSystemService(NotificationManager.class)
                .createNotificationChannel(channel);
        }

        noisy = new BroadcastReceiver() {
            @Override
            public void onReceive(Context context, Intent intent) {
                MainActivity.transport(PAUSE);
            }
        };
        registerReceiver(noisy,
            new IntentFilter(AudioManager.ACTION_AUDIO_BECOMING_NOISY));

        takeAudioFocus();
    }

    // A call, an alarm or another player wants the speaker.
    private void takeAudioFocus() {
        AudioManager audio = (AudioManager)getSystemService(AUDIO_SERVICE);
        if (audio == null) return;

        AudioManager.OnAudioFocusChangeListener listener =
            new AudioManager.OnAudioFocusChangeListener() {
                @Override
                public void onAudioFocusChange(int change) {
                    switch (change) {
                        case AudioManager.AUDIOFOCUS_LOSS:
                        case AudioManager.AUDIOFOCUS_LOSS_TRANSIENT:
                        case AudioManager.AUDIOFOCUS_LOSS_TRANSIENT_CAN_DUCK:
                            MainActivity.transport(PAUSE);
                            break;
                        case AudioManager.AUDIOFOCUS_GAIN:
                            MainActivity.transport(PLAY);
                            break;
                        default:
                            break;
                    }
                }
            };

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            focusRequest = new AudioFocusRequest.Builder(
                    AudioManager.AUDIOFOCUS_GAIN)
                .setAudioAttributes(new AudioAttributes.Builder()
                    .setUsage(AudioAttributes.USAGE_MEDIA)
                    .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                    .build())
                .setOnAudioFocusChangeListener(listener)
                .build();
            audio.requestAudioFocus(focusRequest);
        } else {
            audio.requestAudioFocus(listener, AudioManager.STREAM_MUSIC,
                                    AudioManager.AUDIOFOCUS_GAIN);
        }
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        // With the intent, not a separate call: starting a service is
        // asynchronous, so anything sent straight after finds nothing there.
        if (intent != null && intent.hasExtra("title")) {
            apply(intent.getStringExtra("title"),
                  intent.getStringExtra("artist"),
                  intent.getStringExtra("album"),
                  intent.getLongExtra("duration", 0),
                  intent.getStringExtra("cover"));
        }
        startInForeground();
        // Not sticky: without the app there is nothing for this to control.
        return START_NOT_STICKY;
    }

    @Override
    public void onDestroy() {
        if (noisy != null) { unregisterReceiver(noisy); noisy = null; }

        AudioManager audio = (AudioManager)getSystemService(AUDIO_SERVICE);
        if (audio != null && focusRequest != null
                && Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            audio.abandonAudioFocusRequest(focusRequest);
        }
        focusRequest = null;

        if (session != null) { session.setActive(false); session.release(); }
        session = null;
        running = null;
        super.onDestroy();
    }

    // ---- called from MainActivity, which is called from the native side ----

    static void begin(Context context, String title, String artist,
                      String album, long durationMs, String coverPath) {
        Intent intent = new Intent(context, PlaybackService.class);
        intent.putExtra("title", title);
        intent.putExtra("artist", artist);
        intent.putExtra("album", album);
        intent.putExtra("duration", durationMs);
        intent.putExtra("cover", coverPath);
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            context.startForegroundService(intent);
        } else {
            context.startService(intent);
        }
    }

    static void end(Context context) {
        context.stopService(new Intent(context, PlaybackService.class));
    }

    private void apply(String trackTitle, String trackArtist, String album,
                       long durationMs, String coverPath) {
        title  = trackTitle  == null ? "" : trackTitle;
        artist = trackArtist == null ? "" : trackArtist;
        cover  = (coverPath == null || coverPath.isEmpty())
               ? null : BitmapFactory.decodeFile(coverPath);

        MediaMetadata.Builder meta = new MediaMetadata.Builder()
            .putString(MediaMetadata.METADATA_KEY_TITLE, title)
            .putString(MediaMetadata.METADATA_KEY_ARTIST, artist)
            .putString(MediaMetadata.METADATA_KEY_ALBUM, album == null ? "" : album)
            .putLong(MediaMetadata.METADATA_KEY_DURATION, durationMs);
        if (cover != null) {
            meta.putBitmap(MediaMetadata.METADATA_KEY_ALBUM_ART, cover);
        }
        if (session != null) session.setMetadata(meta.build());
    }

    static void state(boolean isPlaying, long positionMs) {
        PlaybackService self = running;
        if (self == null || self.session == null) return;

        self.playing = isPlaying;
        self.session.setPlaybackState(new PlaybackState.Builder()
            .setActions(PlaybackState.ACTION_PLAY | PlaybackState.ACTION_PAUSE
                      | PlaybackState.ACTION_PLAY_PAUSE
                      | PlaybackState.ACTION_SKIP_TO_NEXT
                      | PlaybackState.ACTION_SKIP_TO_PREVIOUS
                      | PlaybackState.ACTION_SEEK_TO
                      | PlaybackState.ACTION_STOP)
            .setState(isPlaying ? PlaybackState.STATE_PLAYING
                                : PlaybackState.STATE_PAUSED,
                      positionMs, isPlaying ? 1.0f : 0.0f)
            .build());
        self.startInForeground();
    }

    private void startInForeground() {
        Notification notification = build();
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            startForeground(ID, notification,
                            ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK);
        } else {
            startForeground(ID, notification);
        }
    }

    private Notification build() {
        Intent open = new Intent(this, MainActivity.class);
        open.setFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP);
        int flags = PendingIntent.FLAG_UPDATE_CURRENT;
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) {
            flags |= PendingIntent.FLAG_IMMUTABLE;
        }
        PendingIntent tap = PendingIntent.getActivity(this, 0, open, flags);

        Notification.Builder builder =
            (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O)
                ? new Notification.Builder(this, CHANNEL)
                : new Notification.Builder(this);

        builder.setContentTitle(title)
               .setContentText(artist)
               // Alpha only: Android paints this itself.
               .setSmallIcon(R.drawable.ic_notification)
               .setContentIntent(tap)
               .setOngoing(playing)
               .setVisibility(Notification.VISIBILITY_PUBLIC);
        if (cover != null) builder.setLargeIcon(cover);

        builder.addAction(action(android.R.drawable.ic_media_previous,
                                 "Previous", PREVIOUS));
        builder.addAction(playing
            ? action(android.R.drawable.ic_media_pause, "Pause", PAUSE)
            : action(android.R.drawable.ic_media_play,  "Play",  PLAY));
        builder.addAction(action(android.R.drawable.ic_media_next, "Next", NEXT));

        Notification.MediaStyle style = new Notification.MediaStyle()
            .setShowActionsInCompactView(0, 1, 2);
        if (session != null) style.setMediaSession(session.getSessionToken());
        builder.setStyle(style);

        return builder.build();
    }

    private Notification.Action action(int icon, String label, int command) {
        Intent intent = new Intent(this, TransportReceiver.class);
        intent.setAction(TransportReceiver.ACTION);
        intent.putExtra(TransportReceiver.EXTRA, command);
        int flags = PendingIntent.FLAG_UPDATE_CURRENT;
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) {
            flags |= PendingIntent.FLAG_IMMUTABLE;
        }
        PendingIntent pending =
            PendingIntent.getBroadcast(this, command, intent, flags);
        return new Notification.Action.Builder(
            android.graphics.drawable.Icon.createWithResource(this, icon),
            label, pending).build();
    }
}
