package com.maximgimang.injektor;

import android.accessibilityservice.AccessibilityService;
import android.view.accessibility.AccessibilityEvent;

public class ModAccessibilityService extends AccessibilityService {
    public static volatile ModAccessibilityService instance = null;
    public static volatile Runnable onConnectedCallback = null;

    @Override
    protected void onServiceConnected() {
        super.onServiceConnected();
        instance = this;
        Runnable cb = onConnectedCallback;
        if (cb != null) cb.run();
    }

    @Override
    public void onAccessibilityEvent(AccessibilityEvent event) {
    }

    @Override
    public void onInterrupt() {
    }

    @Override
    public void onDestroy() {
        if (instance == this) instance = null;
        super.onDestroy();
    }
}
