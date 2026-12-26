package com.aide.imgui;

import android.content.Context;
import android.graphics.PixelFormat;
import android.opengl.GLSurfaceView;
import android.os.Looper;
import android.view.MotionEvent;

import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicLong;

import javax.microedition.khronos.egl.EGLConfig;
import javax.microedition.khronos.opengles.GL10;

public class ImGuiGLSurfaceView extends GLSurfaceView {

    static {
        System.loadLibrary("native_imgui");
    }

    private static final AtomicLong NEXT_VIEW_ID = new AtomicLong(1L);

    private final long viewId;
    private final float density;
    private final String iniFilePath;
    private final boolean overlayMode;
    private final boolean transparentSurface;
    private volatile Thread glThread;
    private int activePointerId = MotionEvent.INVALID_POINTER_ID;

    public ImGuiGLSurfaceView(Context context) {
        this(context, false, true, false);
    }

    public ImGuiGLSurfaceView(Context context, boolean overlayMode) {
        this(context, overlayMode, true, overlayMode);
    }

    public ImGuiGLSurfaceView(Context context, boolean overlayMode, boolean dialogTextInput) {
        this(context, overlayMode, dialogTextInput, overlayMode);
    }

    public ImGuiGLSurfaceView(
            Context context, boolean overlayMode, boolean dialogTextInput, boolean transparentSurface) {
        super(context);

        this.viewId = NEXT_VIEW_ID.getAndIncrement();
        this.density = context.getResources().getDisplayMetrics().density;
        this.iniFilePath = context.getFilesDir().getAbsolutePath() + "/imgui.ini";
        this.overlayMode = overlayMode;
        this.transparentSurface = overlayMode || transparentSurface;

        setEGLContextClientVersion(3);
        setEGLConfigChooser(8, 8, 8, 8, 16, 0);
        setPreserveEGLContextOnPause(true);

        if (this.transparentSurface) {
            setZOrderOnTop(true);
            getHolder().setFormat(PixelFormat.TRANSLUCENT);
        }
        setFocusable(false);
        setFocusableInTouchMode(false);

        setRenderer(new ImGuiRenderer(this));
        setRenderMode(GLSurfaceView.RENDERMODE_CONTINUOUSLY);
    }

    public void shutdown() {
        activePointerId = MotionEvent.INVALID_POINTER_ID;
        Thread thread = glThread;
        if (thread == null) return;
        if (Thread.currentThread() == thread) {
            nativeShutdown(viewId);
            glThread = null;
            return;
        }
        final CountDownLatch latch = new CountDownLatch(1);
        queueEvent(new Runnable() {
            @Override
            public void run() {
                nativeShutdown(viewId);
                glThread = null;
                latch.countDown();
            }
        });
        try {
            latch.await(150L, TimeUnit.MILLISECONDS);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
    }

    @Override
    public boolean onTouchEvent(MotionEvent event) {
        final int action = event.getActionMasked();
        int pointerIndex = -1;
        if (action == MotionEvent.ACTION_DOWN) {
            activePointerId = event.getPointerId(0);
            pointerIndex = 0;
        } else if (action == MotionEvent.ACTION_POINTER_DOWN) {
            if (activePointerId == MotionEvent.INVALID_POINTER_ID) {
                pointerIndex = event.getActionIndex();
                activePointerId = event.getPointerId(pointerIndex);
            }
        } else {
            pointerIndex = event.findPointerIndex(activePointerId);
        }
        if (pointerIndex < 0) return false;

        final int mappedAction;
        if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN) {
            mappedAction = MotionEvent.ACTION_DOWN;
        } else if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP) {
            mappedAction = MotionEvent.ACTION_UP;
            activePointerId = MotionEvent.INVALID_POINTER_ID;
        } else if (action == MotionEvent.ACTION_CANCEL) {
            mappedAction = MotionEvent.ACTION_CANCEL;
            activePointerId = MotionEvent.INVALID_POINTER_ID;
        } else {
            mappedAction = action;
        }

        final float x = event.getX(pointerIndex);
        final float y = event.getY(pointerIndex);
        final int toolType = event.getToolType(pointerIndex);
        queueEvent(new Runnable() {
            @Override
            public void run() {
                nativeOnTouch(viewId, mappedAction, x, y, toolType);
            }
        });
        return true;
    }

    private static final class ImGuiRenderer implements GLSurfaceView.Renderer {
        private final ImGuiGLSurfaceView view;

        ImGuiRenderer(ImGuiGLSurfaceView view) {
            this.view = view;
        }

        @Override
        public void onSurfaceCreated(GL10 gl, EGLConfig config) {
            view.glThread = Thread.currentThread();
            nativeInit(view.viewId, view.density, view.iniFilePath,
                    view.overlayMode, view.transparentSurface);
        }

        @Override
        public void onSurfaceChanged(GL10 gl, int width, int height) {
            nativeResize(view.viewId, width, height);
        }

        @Override
        public void onDrawFrame(GL10 gl) {
            nativeRender(view.viewId);
        }
    }

    private static native void nativeInit(
            long viewId, float density, String iniPath,
            boolean transparentOverlay, boolean transparentSurface);

    private static native void nativeResize(long viewId, int width, int height);

    private static native boolean nativeRender(long viewId);

    private static native void nativeShutdown(long viewId);

    private static native void nativeOnTouch(long viewId, int action, float x, float y, int toolType);

    public static native void nativeSetMenuVisible(boolean visible);

    public static native boolean nativeIsMenuVisible();

    public static native void nativeClearConfig();

    public static native void nativePutConfig(String key, String value);

    public static native void nativeAppendLog(String line);

    public static native String nativePollEvents();

    public static native int[] nativeGetLogoArgb();
}
