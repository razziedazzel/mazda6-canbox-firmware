package com.mazda.car;

import android.service.notification.NotificationListenerService;

/**
 * Empty notification listener: Android only lists the active media sessions (which music app plays now, for the MODE
 * button) to apps that have notification access. The install script grants it:
 * settings secure enabled_notification_listeners += com.mazda.car/com.mazda.car.MediaListener. Reads nothing.
 */
public class MediaListener extends NotificationListenerService {
}
