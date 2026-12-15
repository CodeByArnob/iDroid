// SPDX-License-Identifier: GPL-3.0-or-later

package dev.arnob.iosruntimenext;

import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;

/**
 * Independent geometric runtime boot animation for iOS Runtime Next (TRADEMARKS.md).
 * Draws a hexagonal core frame with dual orbital arcs and a central runtime indicator node
 * that stabilizes smoothly during startup and breathes gently while waiting.
 */
final class BootAnimation {
    static final float INTRO = 2.4f;
    static final float WIDTH = 200f, TOP = -100f, BOTTOM = 100f;

    private static final int SURFACE = 0xFF112240;
    private static final int CYAN = 0xFF38BDF8;
    private static final int TEAL = 0xFF2DD4BF;
    private static final int WHITE = 0xFFF8FAFC;

    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint stroke = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path hex = new Path();
    private final RectF ringRect = new RectF(-48f, -48f, 48f, 48f);

    BootAnimation() {
        for (int i = 0; i < 6; i++) {
            float angle = (float) (Math.PI / 3.0 * i - Math.PI / 2.0);
            float x = 72f * (float) Math.cos(angle);
            float y = 72f * (float) Math.sin(angle);
            if (i == 0) hex.moveTo(x, y);
            else hex.lineTo(x, y);
        }
        hex.close();
        stroke.setStyle(Paint.Style.STROKE);
        stroke.setStrokeCap(Paint.Cap.ROUND);
        stroke.setStrokeJoin(Paint.Join.ROUND);
    }

    void draw(Canvas c, float cx, float cy, float unit, float t) {
        c.save();
        c.translate(cx, cy);
        c.scale(unit, unit);

        float enter = easeOut(clamp(t / 0.8f));
        float pulse = t > INTRO ? 1f + 0.025f * (float) Math.sin((t - INTRO) * 2.4) : lerp(0.84f, 1f, enter);
        int alpha = Math.round(255f * clamp(t / 0.35f));

        c.save();
        c.scale(pulse, pulse);

        fill.setColor(SURFACE);
        fill.setAlpha(alpha);
        c.drawPath(hex, fill);

        stroke.setColor(CYAN);
        stroke.setAlpha(alpha);
        stroke.setStrokeWidth(5.5f);
        c.drawPath(hex, stroke);

        float rot = (t < INTRO ? t * 75f : INTRO * 75f + (t - INTRO) * 18f);
        c.save();
        c.rotate(rot);
        stroke.setColor(TEAL);
        stroke.setAlpha(alpha);
        stroke.setStrokeWidth(4.5f);
        c.drawArc(ringRect, -135f, 90f, false, stroke);
        c.drawArc(ringRect, 45f, 90f, false, stroke);
        c.restore();

        float coreAlpha = clamp((t - 0.25f) / 0.55f);
        int ca = Math.round(255f * coreAlpha);
        fill.setColor(CYAN);
        fill.setAlpha(ca);
        c.drawCircle(0f, -25f, 8.5f, fill);

        fill.setColor(WHITE);
        fill.setAlpha(ca);
        c.drawRoundRect(-8f, -10f, 8f, 38f, 8f, 8f, fill);

        c.restore();
        c.restore();
    }

    private static float clamp(float v) {
        return Math.max(0f, Math.min(1f, v));
    }

    private static float easeOut(float u) {
        float inv = 1f - u;
        return 1f - inv * inv * inv;
    }

    private static float lerp(float a, float b, float u) {
        return a + (b - a) * u;
    }
}
