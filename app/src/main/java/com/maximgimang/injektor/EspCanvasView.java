package com.maximgimang.injektor;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.RectF;
import android.view.View;

import java.util.ArrayList;
import java.util.List;

public class EspCanvasView extends View {

    public static class EspEntity {
        public float x;
        public float y;
        public float w;
        public float h;
        public String label;
        public int color;
        public float[] bones;

        public EspEntity(float x, float y, float w, float h, String label, int color) {
            this(x, y, w, h, label, color, null);
        }

        public EspEntity(float x, float y, float w, float h, String label, int color, float[] bones) {
            this.x = x;
            this.y = y;
            this.w = w;
            this.h = h;
            this.label = label;
            this.color = color;
            this.bones = bones;
        }
    }

    private final Paint boxPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint linePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint bonePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint fovPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint textPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint hudPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint textBgPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final RectF tmpRect = new RectF();

    private volatile List<EspEntity> entities = new ArrayList<>();
    private volatile String hudText = "";
    private volatile boolean espEnabled = true;
    private volatile boolean snaplinesEnabled = true;
    private volatile boolean skeletonEnabled = true;
    private volatile float fovRadiusNorm = 0f;

    public EspCanvasView(Context context) {
        super(context);
        boxPaint.setStyle(Paint.Style.STROKE);
        boxPaint.setStrokeWidth(3.5f);

        linePaint.setStyle(Paint.Style.STROKE);
        linePaint.setStrokeWidth(2.0f);

        bonePaint.setStyle(Paint.Style.STROKE);
        bonePaint.setStrokeWidth(3.0f);
        bonePaint.setColor(Color.YELLOW);

        fovPaint.setStyle(Paint.Style.STROKE);
        fovPaint.setStrokeWidth(2.5f);
        fovPaint.setColor(0xAA38BDF8);

        textPaint.setColor(Color.WHITE);
        textPaint.setTextSize(28f);

        hudPaint.setColor(Color.parseColor("#38BDF8"));
        hudPaint.setTextSize(30f);

        textBgPaint.setColor(0xBB000000);
        textBgPaint.setStyle(Paint.Style.FILL);
    }

    public void setEspEnabled(boolean enabled) {
        this.espEnabled = enabled;
        postInvalidate();
    }

    public void setSnaplinesEnabled(boolean enabled) {
        this.snaplinesEnabled = enabled;
        postInvalidate();
    }

    public void setSkeletonEnabled(boolean enabled) {
        this.skeletonEnabled = enabled;
        postInvalidate();
    }

    public void setFovRadius(float normRadius) {
        if (Math.abs(this.fovRadiusNorm - normRadius) < 0.0005f) return;
        this.fovRadiusNorm = normRadius;
        postInvalidate();
    }

    public void setEntities(List<EspEntity> list) {
        this.entities = list != null ? list : new ArrayList<EspEntity>();
        postInvalidate();
    }

    public void setHudText(String text) {
        String next = text != null ? text : "";
        if (next.equals(this.hudText)) return;
        this.hudText = next;
        postInvalidate();
    }

    @Override
    protected void onDraw(Canvas canvas) {
        super.onDraw(canvas);
        if (!espEnabled) return;

        float topCenterX = getWidth() / 2f;

        if (fovRadiusNorm > 0.005f) {
            canvas.drawCircle(topCenterX, getHeight() / 2f, fovRadiusNorm * getHeight(), fovPaint);
        }

        String hud = this.hudText;
        if (hud != null && !hud.isEmpty()) {
            float hw = hudPaint.measureText(hud);
            float hx = topCenterX - hw / 2f;
            float hy = 46f;
            canvas.drawRect(hx - 14f, hy - 32f, hx + hw + 14f, hy + 12f, textBgPaint);
            canvas.drawText(hud, hx, hy, hudPaint);
        }

        List<EspEntity> snapshot = this.entities;
        if (snapshot == null || snapshot.isEmpty()) return;

        for (int i = 0; i < snapshot.size(); i++) {
            EspEntity e = snapshot.get(i);
            boxPaint.setColor(e.color);
            linePaint.setColor(e.color);

            float halfW = e.w / 2f;
            float halfH = e.h / 2f;
            tmpRect.set(e.x - halfW, e.y - halfH, e.x + halfW, e.y + halfH);
            canvas.drawRect(tmpRect, boxPaint);

            if (skeletonEnabled && e.bones != null && e.bones.length >= 4) {
                bonePaint.setColor(e.color == Color.RED ? Color.YELLOW : Color.CYAN);
                for (int b = 0; b + 3 < e.bones.length; b += 4) {
                    canvas.drawLine(e.bones[b], e.bones[b + 1], e.bones[b + 2], e.bones[b + 3], bonePaint);
                }
            }

            if (snaplinesEnabled) {
                canvas.drawLine(topCenterX, (float) getHeight(), e.x, e.y + halfH, linePaint);
            }

            if (e.label != null && !e.label.isEmpty()) {
                float tw = textPaint.measureText(e.label);
                float tx = e.x - tw / 2f;
                float ty = e.y - halfH - 12f;
                canvas.drawRect(tx - 6f, ty - 28f, tx + tw + 6f, ty + 8f, textBgPaint);
                canvas.drawText(e.label, tx, ty, textPaint);
            }
        }
    }
}
