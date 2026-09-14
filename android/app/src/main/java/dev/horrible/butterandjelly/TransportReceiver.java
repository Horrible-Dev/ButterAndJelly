// SPDX-License-Identifier: GPL-2.0-or-later
package dev.horrible.butterandjelly;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;

// The buttons on the notification. The session's own callbacks cover the
// lock screen and anything else that speaks to a media session; these cover
// the three the notification draws itself.
public class TransportReceiver extends BroadcastReceiver {
    static final String ACTION = "dev.horrible.butterandjelly.TRANSPORT";
    static final String EXTRA  = "command";

    @Override
    public void onReceive(Context context, Intent intent) {
        if (intent == null || !ACTION.equals(intent.getAction())) return;
        MainActivity.transport(intent.getIntExtra(EXTRA, 0));
    }
}
