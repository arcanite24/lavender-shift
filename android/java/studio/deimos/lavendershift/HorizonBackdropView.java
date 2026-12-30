package studio.deimos.lavendershift;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.LinearGradient;
import android.graphics.Matrix;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RadialGradient;
import android.graphics.RectF;
import android.graphics.Shader;
import android.view.View;

/**
 * Renders the Lavender Shift desktop launcher's signature atmospheric backdrop
 * (MainWindow.xaml): diagonal violet-to-obsidian HeroGradient, subtle top-right
 * lavender sprig watermark (Mark.xaml 400x420 vector), and two layered mountain
 * ridge silhouettes.
 */
final class HorizonBackdropView extends View {
    // Exact normalized ridge coordinates from MainWindow.xaml (1180 x 150 and 1180 x 92).
    private static final float[] BACK_RIDGE_X = {
            0, 0, 70, 120, 190, 260, 330, 400, 470, 560, 630, 720, 800, 880, 960, 1040, 1120, 1180, 1180
    };
    private static final float[] BACK_RIDGE_Y = {
            150, 96, 62, 84, 40, 78, 52, 86, 48, 82, 58, 90, 50, 80, 44, 76, 54, 70, 150
    };
    private static final float[] FRONT_RIDGE_X = {
            0, 0, 40, 60, 90, 120, 170, 230, 290, 340, 400, 470, 540, 600, 660, 740, 820, 880, 950,
            1020, 1090, 1140, 1180, 1180
    };
    private static final float[] FRONT_RIDGE_Y = {
            92, 64, 44, 56, 30, 52, 38, 60, 34, 56, 42, 66, 36, 58, 44, 64, 32, 54, 40,
            62, 38, 52, 44, 92
    };

    // Exact blossom whorl ellipses from launcher/LavenderShift.Launcher/Branding/Mark.xaml (cx, cy, rx, ry).
    private static final float[][] MARK_ELLIPSES = {
            {200f, 34f, 16f, 30f},
            {182f, 70f, 20f, 24f}, {218f, 70f, 20f, 24f}, {200f, 84f, 18f, 24f},
            {176f, 108f, 24f, 26f}, {224f, 108f, 24f, 26f}, {200f, 124f, 22f, 26f},
            {170f, 148f, 28f, 28f}, {230f, 148f, 28f, 28f}, {200f, 166f, 26f, 28f},
            {164f, 190f, 32f, 30f}, {236f, 190f, 32f, 30f}, {200f, 210f, 30f, 30f},
            {158f, 234f, 34f, 30f}, {242f, 234f, 34f, 30f}, {200f, 252f, 32f, 30f},
            {162f, 274f, 30f, 26f}, {238f, 274f, 30f, 26f}, {200f, 290f, 28f, 24f}
    };

    private static final float MARK_REF_W = 400f;
    private static final float MARK_REF_H = 420f;

    private final Paint bgPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint glowPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint markPaint = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
    private final Paint backRidgePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint frontRidgePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path backPath = new Path();
    private final Path frontPath = new Path();
    private final RectF markDest = new RectF();
    private Bitmap markBitmap;

    HorizonBackdropView(Context context) {
        super(context);
        int markId = context.getResources().getIdentifier(
                "launcher_mark", "drawable", context.getPackageName());
        if (markId != 0) {
            markBitmap = BitmapFactory.decodeResource(context.getResources(), markId);
        } else {
            markBitmap = buildBrandMarkBitmap(512, LauncherTheme.FOG);
        }
        markPaint.setAlpha(15); // ~5.8% opacity matching MainWindow.xaml's 0.05 watermark
        backRidgePaint.setStyle(Paint.Style.FILL);
        frontRidgePaint.setStyle(Paint.Style.FILL);
    }

    /**
     * Renders the Lavender Shift vector sprig mark (Mark.xaml) into a crisp
     * transparent Bitmap at the requested pixel height.
     */
    static Bitmap buildBrandMarkBitmap(int heightPx, int color) {
        int h = Math.max(16, heightPx);
        int w = Math.max(16, Math.round(h * (MARK_REF_W / MARK_REF_H)));
        Bitmap bmp = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
        Canvas canvas = new Canvas(bmp);

        Path silhouette = new Path();
        silhouette.setFillType(Path.FillType.WINDING);
        for (float[] e : MARK_ELLIPSES) {
            silhouette.addOval(e[0] - e[2], e[1] - e[3], e[0] + e[2], e[1] + e[3], Path.Direction.CW);
        }
        // Stem
        Path stem = new Path();
        stem.moveTo(195f, 300f);
        stem.lineTo(205f, 300f);
        stem.lineTo(212f, 420f);
        stem.lineTo(188f, 420f);
        stem.close();
        silhouette.op(stem, Path.Op.UNION);

        // Two leaves from the base
        Path leftLeaf = new Path();
        leftLeaf.moveTo(197f, 414f);
        leftLeaf.cubicTo(182f, 378f, 150f, 346f, 104f, 326f);
        leftLeaf.cubicTo(152f, 330f, 188f, 356f, 205f, 394f);
        leftLeaf.close();
        silhouette.op(leftLeaf, Path.Op.UNION);

        Path rightLeaf = new Path();
        rightLeaf.moveTo(203f, 414f);
        rightLeaf.cubicTo(218f, 378f, 250f, 346f, 296f, 326f);
        rightLeaf.cubicTo(248f, 330f, 212f, 356f, 195f, 394f);
        rightLeaf.close();
        silhouette.op(rightLeaf, Path.Op.UNION);

        // Gear knob, lever, and road cutout
        Path cutout = new Path();
        // Knob circle centered at (200, 120) radius 18 matching arc M194,137 A18,18 0 1 1 206,137
        cutout.addCircle(200f, 120f, 18f, Path.Direction.CW);
        Path leverRoad = new Path();
        leverRoad.moveTo(194f, 134f);
        leverRoad.lineTo(206f, 134f);
        leverRoad.lineTo(206f, 188f);
        leverRoad.cubicTo(206f, 200f, 234f, 204f, 234f, 228f);
        leverRoad.cubicTo(234f, 256f, 204f, 274f, 194f, 294f);
        leverRoad.lineTo(186f, 318f);
        leverRoad.lineTo(144f, 318f);
        leverRoad.lineTo(170f, 276f);
        leverRoad.cubicTo(182f, 256f, 214f, 246f, 214f, 228f);
        leverRoad.cubicTo(214f, 212f, 194f, 206f, 194f, 188f);
        leverRoad.close();
        cutout.op(leverRoad, Path.Op.UNION);

        silhouette.op(cutout, Path.Op.DIFFERENCE);

        float scale = h / MARK_REF_H;
        Matrix m = new Matrix();
        m.setScale(scale, scale);
        silhouette.transform(m);

        Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(color);
        canvas.drawPath(silhouette, paint);
        return bmp;
    }

    @Override
    protected void onSizeChanged(int w, int h, int oldw, int oldh) {
        super.onSizeChanged(w, h, oldw, oldh);
        if (w <= 0 || h <= 0) return;

        // HeroGradient from App.xaml
        bgPaint.setShader(new LinearGradient(
                0f, 0f, w, h,
                new int[] {0xFF2A1D45, 0xFF1A1229, 0xFF0E0B12},
                new float[] {0f, 0.45f, 1f},
                Shader.TileMode.CLAMP));

        glowPaint.setShader(new RadialGradient(
                w * 0.18f, h * 0.25f, Math.max(w, h) * 0.65f,
                new int[] {0x1AB59AF0, 0x000E0B12},
                new float[] {0f, 1f},
                Shader.TileMode.CLAMP));

        if (markBitmap != null && markBitmap.getHeight() > 0) {
            float targetH = h * 0.78f;
            float aspect = (float) markBitmap.getWidth() / (float) markBitmap.getHeight();
            float targetW = targetH * aspect;
            float rightMargin = w * 0.04f;
            float topMargin = h * 0.04f;
            markDest.set(w - targetW - rightMargin, topMargin, w - rightMargin, topMargin + targetH);
        }

        float backHeight = Math.max(h * 0.34f, 120f);
        float backTop = h - backHeight;
        buildRidgePath(backPath, BACK_RIDGE_X, BACK_RIDGE_Y, 1180f, 150f, w, backTop, backHeight);
        backRidgePaint.setShader(new LinearGradient(
                0f, backTop, 0f, h,
                0x8C33255A, 0x8C0E0B12,
                Shader.TileMode.CLAMP));

        float frontHeight = Math.max(h * 0.20f, 72f);
        float frontTop = h - frontHeight;
        buildRidgePath(frontPath, FRONT_RIDGE_X, FRONT_RIDGE_Y, 1180f, 92f, w, frontTop, frontHeight);
        frontRidgePaint.setShader(new LinearGradient(
                0f, frontTop, 0f, h,
                0xE622183B, 0xE60E0B12,
                Shader.TileMode.CLAMP));
    }

    private static void buildRidgePath(
            Path path, float[] xs, float[] ys, float refW, float refH,
            float w, float top, float height) {
        path.reset();
        for (int i = 0; i < xs.length; i++) {
            float x = (xs[i] / refW) * w;
            float y = top + (ys[i] / refH) * height;
            if (i == 0) path.moveTo(x, y);
            else path.lineTo(x, y);
        }
        path.close();
    }

    @Override
    protected void onDraw(Canvas canvas) {
        canvas.drawRect(0f, 0f, getWidth(), getHeight(), bgPaint);
        canvas.drawRect(0f, 0f, getWidth(), getHeight(), glowPaint);
        if (markBitmap != null && !markDest.isEmpty()) {
            canvas.drawBitmap(markBitmap, null, markDest, markPaint);
        }
        canvas.drawPath(backPath, backRidgePaint);
        canvas.drawPath(frontPath, frontRidgePaint);
    }
}
