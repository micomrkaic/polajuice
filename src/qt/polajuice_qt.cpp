/*
 * polajuice-qt: a desktop front end on the same engine.
 *
 * The page (web/index.html) reaches the engine through a server or a
 * WebAssembly build; this links it. A look here is what it is
 * everywhere else - the recipe's key=value pairs - and it is turned into
 * a render by the code the command line and 'polajuice serve' use
 * (src/cli/look.c), so an export from this window is the CLI's export.
 *
 * One file, Qt Widgets, Qt 6 or Qt 5. The engine is not re-entrant in
 * places (its scratch pool, the raw decoder's last-lens note, the film
 * library's lookup), so every call that loads or renders runs on one
 * worker thread, in turn; the window only ever reads static tables.
 *
 * Hidden switches for the tests (scripts/test_qt.sh), which run it with
 * QT_QPA_PLATFORM=offscreen:
 *   --render-to OUT [--max N]   render the look through the worker and
 *                               save it, then quit
 *   --screenshot OUT.png        grab the window after the first render
 *   --selftest                  drive the controls and check what follows
 */
#include <QtWidgets>

#include <atomic>
#include <cmath>
#include <deque>
#include <functional>
#include <memory>
#include <vector>

extern "C" {
#include "polajuice.h"
#include "../cli/look.h"
#include "../cli/filmlib.h"
#include "../cli/heic.h"
}

typedef QPair<QByteArray, QByteArray> Pair;
typedef QList<Pair> Params;

/* ---- pictures -------------------------------------------------------- */

static QPointF eventPos(const QMouseEvent *e)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return e->position();
#else
    return e->localPos();
#endif
}

static const uchar *srgbTable()
{
    enum { N = 16384 };
    static uchar table[N + 1];
    static bool made = false;
    if (!made) {
        for (int i = 0; i <= N; ++i) {
            double v = (double)i / N;
            double s = v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1.0 / 2.4) - 0.055;
            table[i] = (uchar)std::lround(s * 255.0);
        }
        made = true;
    }
    return table;
}

/* linear light to what a screen takes */
static QImage toQImage(const PjImage *image)
{
    const int w = (int)pj_image_width(image), h = (int)pj_image_height(image);
    QImage out(w, h, QImage::Format_RGB888);
    const float *px = pj_image_pixels_const(image);
    const uchar *table = srgbTable();
    for (int y = 0; y < h; ++y) {
        uchar *row = out.scanLine(y);
        const float *p = px + (size_t)y * (size_t)w * 3;
        for (int i = 0; i < w * 3; ++i) {
            float v = p[i];
            v = v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
            row[i] = table[(int)(v * 16384.0f + 0.5f)];
        }
    }
    return out;
}

/* a quieter label in whatever theme is on: the text color, part way to
 * the window's */
static void quiet(QLabel *label, bool italic = false)
{
    QPalette pal = label->palette();
    const QColor text = pal.color(QPalette::WindowText), back = pal.color(QPalette::Window);
    pal.setColor(QPalette::WindowText, QColor((text.red() * 2 + back.red()) / 3, (text.green() * 2 + back.green()) / 3, (text.blue() * 2 + back.blue()) / 3));
    label->setPalette(pal);
    QFont f = label->font();
    f.setItalic(italic);
    f.setPointSizeF(qMax(7.0, f.pointSizeF() * 0.9));
    label->setFont(f);
}

static bool isImageName(const QString &name)
{
    static const char *ext[] = {"jpg", "jpeg", "png", "nef", "dng", "ppm", "heic", "heif", "tif", "tiff"};
    const QString suffix = QFileInfo(name).suffix().toLower();
    for (const char *e : ext) if (suffix == QLatin1String(e)) return true;
    return false;
}

/* NAME_camera.jpg is one of our exports: a folder can be run again
 * without rendering its renders */
static bool isExportName(const QString &name)
{
    const QString base = QFileInfo(name).completeBaseName();
    for (size_t i = 0; i < pj_preset_count(); ++i)
        if (base.endsWith(QLatin1Char('_') + QString::fromLatin1(pj_preset_name(i)))) return true;
    return false;
}

struct Source {
    PjImage *full = nullptr;
    PjImage *preview = nullptr, *small = nullptr;   /* made and used by the worker only */
    size_t previewDim = 0, smallDim = 0;
    QString path;
    bool raw = false;
    size_t width = 0, height = 0;
    ~Source() { pj_image_free(full); pj_image_free(preview); pj_image_free(small); }
};
typedef std::shared_ptr<Source> SourcePtr;
Q_DECLARE_METATYPE(SourcePtr)

/* The three pictures the window can hold, and where each one's pixels sit
 * in the file's own frame: the engine's geometry (crop, print border,
 * trim, straightening), which is what lets two of them be laid over each
 * other so that the photographs coincide. */
enum Kind { Original = 0, Pinned = 1, Current = 2 };

struct Geo {
    double origW = 0, origH = 0, trimX = 0, trimY = 0, cropX = 0, cropY = 0, cropW = 0, cropH = 0,
           placeX = 0, placeY = 0, outW = 0, outH = 0, rot = 0;
    static Geo identity(double w, double h)
    {
        Geo g;
        g.origW = g.cropW = g.outW = w;
        g.origH = g.cropH = g.outH = h;
        return g;
    }
    static Geo of(const PjGeometry &e)
    {
        Geo g;
        g.origW = (double)(e.orig_w ? e.orig_w : e.in_w); g.origH = (double)(e.orig_h ? e.orig_h : e.in_h);
        g.trimX = (double)e.trim_x; g.trimY = (double)e.trim_y;
        g.cropX = (double)e.crop_x; g.cropY = (double)e.crop_y; g.cropW = (double)e.crop_w; g.cropH = (double)e.crop_h;
        g.placeX = (double)e.place_x; g.placeY = (double)e.place_y; g.outW = (double)e.out_w; g.outH = (double)e.out_h;
        g.rot = (double)e.rotate;
        return g;
    }
    /* the same picture at another size: a pinned preview against a full render */
    Geo scaled(double k) const
    {
        Geo g = *this;
        g.origW *= k; g.origH *= k; g.trimX *= k; g.trimY *= k; g.cropX *= k; g.cropY *= k; g.cropW *= k; g.cropH *= k;
        g.placeX *= k; g.placeY *= k; g.outW *= k; g.outH *= k;
        return g;
    }
    /* a point of the file's frame, in this picture's own pixels */
    QPointF fromFile(const QPointF &f) const
    {
        QPointF c(origW / 2.0, origH / 2.0), d = f - c;
        const double a = rot * 3.14159265358979323846 / 180.0;
        QPointF turned(c.x() + d.x() * std::cos(a) - d.y() * std::sin(a), c.y() + d.x() * std::sin(a) + d.y() * std::cos(a));
        return turned - QPointF(trimX + cropX - placeX, trimY + cropY - placeY);
    }
};

/* Where two pictures go in a view so that their photographs coincide:
 * the shown one and, left of a divider, the other. As on the page:
 * left pixel u is file pixel u - placeL + cropL + trimL, which is shown
 * pixel that - trimS - cropS + placeS; a difference in straightening is
 * a turn of the left picture about the file's center; and the fit is on
 * the photographs, not on a print's border. */
struct Placement {
    bool valid = false, wiping = false;
    double sc = 1.0, rot = 0.0;
    QRectF shown, left;
    QPointF pivot;               /* the file's center, on screen */
    double frameLeft = 0, frameRight = 0;
};

static Placement placeWipe(const Geo &gS, const Geo &leftGeo, double vw, double vh, bool actual, const QPointF &pan)
{
    Placement out;
    if (gS.origW <= 0 || leftGeo.origW <= 0 || gS.outW <= 0) return out;
    const Geo gL = leftGeo.scaled(gS.origW / leftGeo.origW);
    const double dx = gS.placeX - gS.cropX - gS.trimX + gL.trimX + gL.cropX - gL.placeX;
    const double dy = gS.placeY - gS.cropY - gS.trimY + gL.trimY + gL.cropY - gL.placeY;
    const double minX = qMin(0.0, dx), minY = qMin(0.0, dy);
    const double maxX = qMax(gS.outW, dx + gL.outW), maxY = qMax(gS.outH, dy + gL.outH);
    const double pMinX = qMin(gS.placeX, dx + gL.placeX), pMinY = qMin(gS.placeY, dy + gL.placeY);
    const double pMaxX = qMax(gS.placeX + gS.cropW, dx + gL.placeX + gL.cropW);
    const double pMaxY = qMax(gS.placeY + gS.cropH, dy + gL.placeY + gL.cropH);
    const double pw = qMax(1.0, pMaxX - pMinX), ph = qMax(1.0, pMaxY - pMinY);
    const double sc = actual ? 1.0 : qMin(vw / pw, vh / ph);
    double ox, oy;
    if (actual) {
        ox = qMax(0.0, (vw - (maxX - minX) * sc) / 2.0) - minX * sc + pan.x();
        oy = qMax(0.0, (vh - (maxY - minY) * sc) / 2.0) - minY * sc + pan.y();
    } else {
        ox = (vw - pw * sc) / 2.0 - pMinX * sc;
        oy = (vh - ph * sc) / 2.0 - pMinY * sc;
    }
    out.valid = out.wiping = true;
    out.sc = sc;
    out.shown = QRectF(ox, oy, gS.outW * sc, gS.outH * sc);
    out.left = QRectF(ox + dx * sc, oy + dy * sc, gL.outW * sc, gL.outH * sc);
    out.rot = gS.rot - gL.rot;
    out.pivot = out.left.topLeft() + QPointF(gL.origW / 2.0 - gL.trimX - gL.cropX + gL.placeX, gL.origH / 2.0 - gL.trimY - gL.cropY + gL.placeY) * sc;
    out.frameLeft = qMax(0.0, qMin(out.shown.left(), out.left.left()));
    out.frameRight = qMin(vw, qMax(out.shown.right(), out.left.right()));
    return out;
}

struct Rendered {
    quint64 generation = 0;
    QImage image, original;          /* original only when the preview was rebuilt */
    Geo geo, originalGeo;
    Params params;
    QString recipe, error;
    double ms = 0.0;
    QVector<float> ref, live;        /* the tone curve, 97 points from -9 to +2.5 stops */
    float handles[PJ_TONE_BANDS][2] = {{0, 0}, {0, 0}, {0, 0}, {0, 0}};
    float limit = 1.0f;
    bool curve = false;
};
Q_DECLARE_METATYPE(Rendered)

/* ---- the worker: everything that touches the engine ------------------- */

struct Job {
    enum Kind { Load, Render, Export, Batch, Full, Cell } kind = Render;
    int tag = 0, index = 0;          /* Full: which picture; Cell: which cell */
    quint64 token = 0;               /* stale Full and Cell jobs are dropped */
    SourcePtr source;
    Params params;
    size_t maxDim = 0;
    quint64 generation = 0;
    QString path, out;
    QStringList files;
    int quality = 92;
};

class Engine : public QThread {
    Q_OBJECT
public:
    ~Engine() override { stop(); }
    void post(const Job &job)
    {
        QMutexLocker lock(&mutex);
        if (job.kind == Job::Render) { latest = job; haveLatest = true; }   /* only the newest look matters */
        else queue.push_back(job);
        wake.wakeOne();
    }
    void stop()
    {
        { QMutexLocker lock(&mutex); quit = true; wake.wakeOne(); }
        cancel = true;
        wait();
    }
    std::atomic<bool> cancel{false};
    std::atomic<quint64> fullToken[3] = {{0}, {0}, {0}}, sheetToken{0};

    static bool build(Look *look, const Params &params, QString *error)
    {
        std::vector<LookParam> lp;
        lp.reserve((size_t)params.size());
        for (const Pair &p : params) lp.push_back({p.first.constData(), p.second.constData()});
        char msg[512] = "";
        if (!look_from_params(look, lp.data(), lp.size(), "polajuice", msg, sizeof msg) ||
            !look_prepare(look, "polajuice", msg, sizeof msg)) {
            *error = QString::fromUtf8(msg);
            return false;
        }
        return true;
    }

    static PjImage *load(const QString &path, QString *error)
    {
        PjError e = {{0}};
        QByteArray file = QFile::encodeName(path);
        char jpg[4096], msg[512] = "";
        if (heic_is(file.constData())) {
            if (!heic_convert(file.constData(), jpg, sizeof jpg, msg, sizeof msg)) { *error = QString::fromUtf8(msg); return nullptr; }
            file = jpg;
        }
        PjImage *image = pj_image_load(file.constData(), &e);
        if (!image) *error = QString::fromUtf8(e.message);
        return image;
    }

    /* one file through a look at full size, written beside the others */
    static bool exportOne(const PjImage *source, const Params &params, const QString &out, int quality, QString *error)
    {
        Look look;
        if (!build(&look, params, error)) return false;
        PjError e = {{0}};
        PjImage *result = look_render(&look, source, 0, &e);
        look_release(&look);
        if (!result) { *error = QString::fromUtf8(e.message); return false; }
        pj_jpeg_set_quality(quality);
        bool ok = pj_image_save(result, QFile::encodeName(out).constData(), &e);
        pj_image_free(result);
        if (!ok) *error = QString::fromUtf8(e.message);
        return ok;
    }

signals:
    void loaded(SourcePtr source, QString error);
    void rendered(Rendered result);
    void exported(QString path, QString error);
    void batchProgress(int done, int total, QString name);
    void batchDone(int written, int failed, QString errors);
    void fullReady(int tag, quint64 token, QImage image, QString error);
    void cellReady(quint64 sheet, int index, QImage image, QString error);

protected:
    void run() override
    {
        for (;;) {
            Job job;
            {
                QMutexLocker lock(&mutex);
                while (!quit && queue.empty() && !haveLatest) wake.wait(&mutex);
                if (quit) return;
                /* the look on view first: a sheet of cells or a full-size
                 * render for the loupe must not hold the preview up */
                if (haveLatest) { job = latest; haveLatest = false; latest = Job(); }
                else { job = queue.front(); queue.pop_front(); }
            }
            switch (job.kind) {
            case Job::Load: doLoad(job); break;
            case Job::Render: doRender(job); break;
            case Job::Export: {
                QString error;
                exportOne(job.source->full, job.params, job.out, job.quality, &error);
                emit exported(job.out, error);
                break;
            }
            case Job::Batch: doBatch(job); break;
            case Job::Full: doFull(job); break;
            case Job::Cell: doCell(job); break;
            }
        }
    }

private:
    void doLoad(const Job &job)
    {
        QString error;
        SourcePtr source(new Source);
        source->path = job.path;
        source->full = load(job.path, &error);
        if (source->full) {
            source->raw = pj_image_is_scene_linear(source->full);
            source->width = pj_image_width(source->full);
            source->height = pj_image_height(source->full);
        }
        emit loaded(source->full ? source : SourcePtr(), error);
    }

    void doRender(const Job &job)
    {
        Rendered r;
        r.generation = job.generation;
        QElapsedTimer timer;
        timer.start();
        Source *s = job.source.get();
        PjError e = {{0}};
        bool rebuilt = false;
        const PjImage *in = sized(s, job.maxDim, &s->preview, &s->previewDim, &rebuilt, &e);
        if (rebuilt && in) {
            r.original = original(in);
            r.originalGeo = Geo::identity((double)pj_image_width(in), (double)pj_image_height(in));
        }
        Look look;
        if (!in) r.error = QString::fromUtf8(e.message);
        else if (build(&look, job.params, &r.error)) {
            PjGeometry geom;
            pj_render_geometry_opt(look.camera, pj_image_width(in), pj_image_height(in), &look.options, &geom);
            PjImage *out = look_render(&look, in, 0, &e);
            if (!out) r.error = QString::fromUtf8(e.message);
            else {
                r.image = toQImage(out);
                r.geo = Geo::of(geom);
                r.params = job.params;
                r.recipe = QString::fromUtf8(look.recipe);
                pj_image_free(out);
                r.ref.resize(97);
                r.live.resize(97);
                r.curve = pj_tone_curve(look.camera, &look.options, s->raw, 97, -9.0f, 2.5f,
                                        r.ref.data(), r.live.data(), r.handles, &r.limit, &e);
            }
            look_release(&look);
        }
        r.ms = (double)timer.nsecsElapsed() / 1e6;
        emit rendered(r);
    }

    /* the source at a long edge of at most 'dim' (0: as it is), kept in a
     * slot: the look changes far more often than the size it is shown at.
     * 'rebuilt' says the slot was made anew. */
    static const PjImage *sized(Source *s, size_t dim, PjImage **slot, size_t *slotDim, bool *rebuilt, PjError *e)
    {
        const size_t none = (size_t)-1;
        if (!dim || (s->width <= dim && s->height <= dim)) {
            if (*slotDim != none) { pj_image_free(*slot); *slot = nullptr; *slotDim = none; *rebuilt = true; }
            return s->full;
        }
        if (!*slot || *slotDim != dim) {
            pj_image_free(*slot);
            *slot = pj_image_new(s->width, s->height, e);
            if (*slot) {
                memcpy(pj_image_pixels(*slot), pj_image_pixels_const(s->full), s->width * s->height * 3 * sizeof(float));
                pj_image_copy_flags(*slot, s->full);
                *slot = pj_image_downscale(*slot, dim, e);
            }
            *slotDim = dim;
            *rebuilt = true;
        }
        return *slot;
    }

    /* a picture at full size, for the loupe */
    void doFull(const Job &job)
    {
        if (job.token != fullToken[job.tag]) return;
        QImage image;
        QString error;
        if (job.tag == Original) image = original(job.source->full);
        else {
            Look look;
            if (build(&look, job.params, &error)) {
                PjError e = {{0}};
                PjImage *out = look_render(&look, job.source->full, 0, &e);
                look_release(&look);
                if (out) { image = toQImage(out); pj_image_free(out); }
                else error = QString::fromUtf8(e.message);
            }
        }
        emit fullReady(job.tag, job.token, image, error);
    }

    /* one cell of a bracket or a contact sheet */
    void doCell(const Job &job)
    {
        if (job.token != sheetToken) return;
        QImage image;
        QString error;
        PjError e = {{0}};
        bool rebuilt = false;
        Source *s = job.source.get();
        const PjImage *in = sized(s, job.maxDim, &s->small, &s->smallDim, &rebuilt, &e);
        Look look;
        if (!in) error = QString::fromUtf8(e.message);
        else if (build(&look, job.params, &error)) {
            PjImage *out = look_render(&look, in, 0, &e);
            look_release(&look);
            if (out) { image = toQImage(out); pj_image_free(out); }
            else error = QString::fromUtf8(e.message);
        }
        emit cellReady(job.token, job.index, image, error);
    }

    /* the file as a straight print: what "original" shows */
    static QImage original(const PjImage *image)
    {
        if (!pj_image_is_scene_linear(image)) return toQImage(image);
        PjError e = {{0}};
        PjImage *copy = pj_image_new(pj_image_width(image), pj_image_height(image), &e);
        if (!copy) return QImage();
        memcpy(pj_image_pixels(copy), pj_image_pixels_const(image), pj_image_width(image) * pj_image_height(image) * 3 * sizeof(float));
        pj_image_copy_flags(copy, image);
        pj_image_scene_to_display(copy, 0.0f);
        QImage out = toQImage(copy);
        pj_image_free(copy);
        return out;
    }

    void doBatch(const Job &job)
    {
        int written = 0, failed = 0, done = 0;
        QStringList errors;
        QByteArray camera;
        for (const Pair &p : job.params) if (p.first == "camera") camera = p.second;
        for (const QString &file : job.files) {
            if (cancel) break;
            emit batchProgress(done++, (int)job.files.size(), QFileInfo(file).fileName());
            QString error;
            PjImage *source = load(file, &error);
            QFileInfo info(file);
            const QString out = info.dir().filePath(info.completeBaseName() + QLatin1Char('_') + QString::fromLatin1(camera) + QStringLiteral(".jpg"));
            if (source && exportOne(source, job.params, out, job.quality, &error)) ++written;
            else { ++failed; errors << info.fileName() + QStringLiteral(": ") + error; }
            pj_image_free(source);
        }
        emit batchDone(written, failed, errors.join(QStringLiteral("\n")));
    }

    QMutex mutex;
    QWaitCondition wake;
    std::deque<Job> queue;
    Job latest;
    bool haveLatest = false, quit = false;
};

/* ---- the picture ------------------------------------------------------ */

class ImageView : public QWidget {
    Q_OBJECT
public:
    explicit ImageView(QWidget *parent = nullptr) : QWidget(parent)
    {
        setMinimumSize(320, 240);
        setAcceptDrops(true);
        setFocusPolicy(Qt::StrongFocus);
        setMouseTracking(true);
    }
    static QString kindName(Kind k) { return k == Original ? tr("original") : k == Pinned ? tr("A") : tr("current"); }

    void setLayer(Kind k, const QImage &image, const Geo &geo)
    {
        pm[k] = image.isNull() ? QPixmap() : QPixmap::fromImage(image);
        geo_[k] = geo.outW > 0 ? geo : Geo::identity(image.width(), image.height());
        update();
    }
    /* the current picture becomes A, as it stands */
    void pin() { pm[Pinned] = pm[Current]; geo_[Pinned] = geo_[Current]; full[Pinned] = full[Current]; update(); }
    bool has(Kind k) const { return !pm[k].isNull(); }
    void clear()
    {
        for (int k = 0; k < 3; ++k) { pm[k] = QPixmap(); full[k] = QImage(); }
        hint.clear();
        update();
    }
    void setHint(const QString &text) { hint = text; update(); }

    void setShown(Kind k) { shown = k; update(); }
    void holdOriginal(bool on) { held = on; update(); }
    /* what is on view: the choice, if there is such a picture */
    Kind shownKind() const
    {
        if (held && has(Original)) return Original;
        if (shown == Pinned && has(Pinned)) return Pinned;
        if (shown == Original && has(Original)) return Original;
        return Current;
    }
    void setWipe(bool on) { wiping = on; update(); }
    bool wipe() const { return wiping; }
    void setWipeAgainst(Kind k) { against = k; update(); }
    void setWipeAt(double x) { wipeX = qBound(0.0, x, 1.0); update(); }
    /* what lies left of the divider: the choice, unless it is the picture
     * on view or does not exist, when it is that picture's counterpart */
    Kind leftKind() const
    {
        const Kind s = shownKind();
        Kind k = against;
        if (k == Pinned && !has(Pinned)) k = Original;
        if (k == s) k = s == Current ? Original : Current;
        return k;
    }
    void setActualSize(bool on) { actual = on; pan = QPointF(0, 0); update(); }
    bool actualSize() const { return actual; }
    QSize imageSize() const { return pm[Current].size(); }

    /* the loupe: the full-size picture under the pointer, one to one */
    void setLoupe(bool on) { loupe = on; update(); }
    bool loupeOn() const { return loupe; }
    void setFull(Kind k, const QImage &image) { full[k] = image; update(); }
    bool hasFull(Kind k) const { return !full[k].isNull(); }
    QSize fullSize(Kind k) const { return full[k].size(); }
    void setPointer(const QPointF &p) { pointer = p; inside = true; update(); }
    bool pointerInside() const { return inside; }

    /* where everything is, for painting and for the pointer */
    Placement placement() const
    {
        const Kind s = shownKind();
        Placement out;
        if (pm[s].isNull()) return out;
        const Kind l = leftKind();
        if (wiping && l != s && !pm[l].isNull()) {
            out = placeWipe(geo_[s], geo_[l], width(), height(), actual, pan);
            if (out.valid) return out;
        }
        out.valid = true;
        if (actual) {
            QSizeF size = pm[s].size();
            QPointF origin((width() - size.width()) / 2.0, (height() - size.height()) / 2.0);
            if (size.width() > width()) origin.setX(qBound(width() - size.width(), pan.x() + origin.x(), 0.0));
            if (size.height() > height()) origin.setY(qBound(height() - size.height(), pan.y() + origin.y(), 0.0));
            out.shown = QRectF(origin, size);
        } else {
            QSizeF size = QSizeF(pm[s].size()).scaled(size_(), Qt::KeepAspectRatio);
            out.shown = QRectF(QPointF((width() - size.width()) / 2.0, (height() - size.height()) / 2.0), size);
            out.sc = size.width() / qMax(1, pm[s].width());
        }
        return out;
    }
    double dividerAt(const Placement &pl) const { return pl.frameLeft + wipeX * (pl.frameRight - pl.frameLeft); }

signals:
    void dropped(QString path);
    void resized();
    void loupeWants(int kind);

protected:
    QSizeF size_() const { return QSizeF(width(), height()); }

    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.fillRect(rect(), QColor(38, 36, 33));
        const Placement pl = placement();
        if (!pl.valid) {
            p.setPen(QColor(170, 166, 158));
            p.drawText(rect(), Qt::AlignCenter, hint.isEmpty() ? tr("Open a photograph (Ctrl+O), or drop one here") : hint);
            return;
        }
        const Kind s = shownKind(), l = leftKind();
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        if (!pl.wiping) {
            p.drawPixmap(pl.shown, pm[s], QRectF(pm[s].rect()));
            if (s != Current) label(p, pl.shown.adjusted(8, 6, -8, -6), kindName(s), Qt::AlignLeft | Qt::AlignTop);
        } else {
            const double x = dividerAt(pl);
            p.save();
            p.setClipRect(QRectF(x, 0, width() - x, height()));
            p.drawPixmap(pl.shown, pm[s], QRectF(pm[s].rect()));
            p.restore();
            p.save();
            p.setClipRect(QRectF(0, 0, x, height()));
            if (pl.rot != 0.0) { p.translate(pl.pivot); p.rotate(pl.rot); p.translate(-pl.pivot); }
            p.drawPixmap(pl.left, pm[l], QRectF(pm[l].rect()));
            p.restore();
            p.setPen(QPen(QColor(255, 255, 255, 230), 2));
            p.drawLine(QPointF(x, 0), QPointF(x, height()));
            p.setPen(QPen(QColor(0, 0, 0, 160), 1));
            p.drawLine(QPointF(x + 1.5, 0), QPointF(x + 1.5, height()));
            label(p, QRectF(0, 6, x - 8, 20), kindName(l), Qt::AlignRight | Qt::AlignTop);
            label(p, QRectF(x + 8, 6, width() - x - 8, 20), kindName(s), Qt::AlignLeft | Qt::AlignTop);
        }
        if (loupe && inside) paintLoupe(p, pl);
    }

    static void label(QPainter &p, const QRectF &box, const QString &text, int align)
    {
        QRectF r = p.boundingRect(box, align, text).adjusted(-4, -1, 4, 1);
        p.fillRect(r, QColor(0, 0, 0, 150));
        p.setPen(Qt::white);
        p.drawText(box, align, text);
    }

    /* the picture under the pointer and where in it, 0..1 each way */
    bool under(const Placement &pl, Kind *kind, QPointF *at) const
    {
        QRectF box = pl.shown;
        *kind = shownKind();
        if (pl.wiping && pointer.x() < dividerAt(pl)) {
            if (pl.rot != 0.0) return false;          /* a turned picture: the other side only */
            box = pl.left;
            *kind = leftKind();
        }
        if (!box.contains(pointer) || box.width() <= 0) return false;
        *at = QPointF((pointer.x() - box.left()) / box.width(), (pointer.y() - box.top()) / box.height());
        return true;
    }

    void paintLoupe(QPainter &p, const Placement &pl)
    {
        Kind kind;
        QPointF at;
        if (!under(pl, &kind, &at)) return;
        const int side = qMin(300, qMin(width(), height()) / 2);
        QRectF box(pointer.x() + 24, pointer.y() + 24, side, side);
        if (box.right() > width() - 4) box.moveRight(pointer.x() - 24);
        if (box.bottom() > height() - 4) box.moveBottom(pointer.y() - 24);
        p.fillRect(box, QColor(20, 19, 17));
        QString caption;
        if (full[kind].isNull()) caption = tr("%1: rendering at full size ...").arg(kindName(kind));
        else {
            const QImage &f = full[kind];
            QRectF src(at.x() * f.width() - side / 2.0, at.y() * f.height() - side / 2.0, side, side);
            p.setRenderHint(QPainter::SmoothPixmapTransform, false);
            p.drawImage(box, f, src);
            caption = tr("%1 1:1 of %2 × %3").arg(kindName(kind)).arg(f.width()).arg(f.height());
        }
        p.setPen(QPen(QColor(255, 255, 255, 220), 1.5));
        p.setBrush(Qt::NoBrush);
        p.drawRect(box);
        label(p, box.adjusted(6, 4, -6, -4), caption, Qt::AlignLeft | Qt::AlignBottom);
    }

    void resizeEvent(QResizeEvent *) override { emit resized(); }
    void leaveEvent(QEvent *) override { inside = false; update(); }
    void wipeTo(const QPointF &pos)
    {
        const Placement pl = placement();
        if (pl.wiping && pl.frameRight > pl.frameLeft) setWipeAt((pos.x() - pl.frameLeft) / (pl.frameRight - pl.frameLeft));
    }
    void mousePressEvent(QMouseEvent *e) override
    {
        last = eventPos(e);
        dragging = e->button() == Qt::LeftButton;
        if (dragging && wiping) wipeTo(last);
    }
    void mouseReleaseEvent(QMouseEvent *) override { dragging = false; }
    void mouseMoveEvent(QMouseEvent *e) override
    {
        const QPointF pos = eventPos(e);
        if (dragging && wiping) wipeTo(pos);
        else if (dragging && actual) pan += pos - last;
        last = pos;
        pointer = pos;
        inside = true;
        if (loupe) {
            Kind kind;
            QPointF at;
            if (under(placement(), &kind, &at) && full[kind].isNull()) emit loupeWants(kind);
        }
        update();
    }
    void dragEnterEvent(QDragEnterEvent *e) override { if (e->mimeData()->hasUrls()) e->acceptProposedAction(); }
    void dropEvent(QDropEvent *e) override
    {
        const QList<QUrl> urls = e->mimeData()->urls();
        if (!urls.isEmpty() && urls.first().isLocalFile()) emit dropped(urls.first().toLocalFile());
    }

private:
    QPixmap pm[3];
    Geo geo_[3];
    QImage full[3];
    QString hint;
    Kind shown = Current, against = Original;
    bool held = false, wiping = false, actual = false, loupe = false, inside = false, dragging = false;
    double wipeX = 0.5;
    QPointF pan, last, pointer;
};

/* ---- a sheet of small renders: a bracket, or a contact sheet ----------- */

class SheetView : public QWidget {
    Q_OBJECT
public:
    struct Cell { QByteArray value; QString caption; QPixmap pm; bool current = false, failed = false, done = false; };
    explicit SheetView(QWidget *parent = nullptr) : QWidget(parent) { setMouseTracking(true); setFocusPolicy(Qt::StrongFocus); }
    void begin(const QString &head, const QVector<Cell> &list)
    {
        title = head;
        cells = list;
        hover = -1;
        cols = qMax(3, (int)std::ceil(std::sqrt((double)cells.size())));
        rows = qMax(3, (int)std::ceil(cells.size() / (double)cols));
        update();
    }
    void setCell(int i, const QImage &image, bool failed)
    {
        if (i < 0 || i >= cells.size()) return;
        cells[i].pm = QPixmap::fromImage(image);
        cells[i].failed = failed;
        cells[i].done = true;
        update();
    }
    int columns() const { return cols; }
    int count() const { return (int)cells.size(); }
    int finished() const { int n = 0; for (const Cell &c : cells) n += c.done; return n; }
    const Cell &cell(int i) const { return cells[i]; }

signals:
    void taken(int index);
    void closed();

protected:
    QRectF box(int i) const
    {
        const double top = 30, w = width() / (double)cols, h = (height() - top) / (double)rows;
        return QRectF((i % cols) * w, top + (i / cols) * h, w, h).adjusted(4, 4, -4, -4);
    }
    int at(const QPointF &pos) const
    {
        for (int i = 0; i < cells.size(); ++i) if (box(i).contains(pos)) return i;
        return -1;
    }
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.fillRect(rect(), QColor(38, 36, 33));
        p.setPen(QColor(230, 226, 218));
        p.drawText(QRectF(10, 0, width() - 20, 30), Qt::AlignVCenter | Qt::AlignLeft, title);
        p.drawText(QRectF(10, 0, width() - 20, 30), Qt::AlignVCenter | Qt::AlignRight, tr("click a picture to take it — Esc closes"));
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        for (int i = 0; i < cells.size(); ++i) {
            const Cell &c = cells[i];
            const QRectF b = box(i), pic = b.adjusted(0, 0, 0, -18);
            if (!c.pm.isNull()) {
                QSizeF s = QSizeF(c.pm.size()).scaled(pic.size(), Qt::KeepAspectRatio);
                p.drawPixmap(QRectF(pic.center() - QPointF(s.width() / 2, s.height() / 2), s), c.pm, QRectF(c.pm.rect()));
            } else {
                p.setPen(QColor(120, 116, 108));
                p.drawText(pic, Qt::AlignCenter, c.failed ? tr("failed") : tr("..."));
            }
            if (c.current || i == hover) {
                p.setPen(QPen(c.current ? QColor(235, 104, 52) : QColor(255, 255, 255, 170), c.current ? 2.5 : 1.5));
                p.setBrush(Qt::NoBrush);
                p.drawRect(b);
            }
            p.setPen(c.current ? QColor(255, 190, 150) : QColor(230, 226, 218));
            p.drawText(QRectF(b.left(), b.bottom() - 17, b.width(), 16), Qt::AlignCenter,
                       p.fontMetrics().elidedText(c.caption, Qt::ElideMiddle, (int)b.width() - 6));
        }
    }
    void mouseMoveEvent(QMouseEvent *e) override
    {
        int h = at(eventPos(e));
        if (h != hover) { hover = h; update(); }
    }
    void mouseReleaseEvent(QMouseEvent *e) override
    {
        int i = at(eventPos(e));
        if (i >= 0 && !cells[i].failed) emit taken(i);
    }
    void keyPressEvent(QKeyEvent *e) override
    {
        if (e->key() == Qt::Key_Escape) emit closed();
        else QWidget::keyPressEvent(e);
    }

private:
    QString title;
    QVector<Cell> cells;
    int cols = 3, rows = 3, hover = -1;
};

/* ---- the histogram ---------------------------------------------------- */

class Histogram : public QWidget {
    Q_OBJECT
public:
    explicit Histogram(QWidget *parent = nullptr) : QWidget(parent) { setFixedHeight(92); setMinimumWidth(200); }
    void setImage(const QImage &image)
    {
        memset(bins, 0, sizeof bins);
        total = 0;
        if (!image.isNull()) {
            const int step = qMax(1, qMax(image.width(), image.height()) / 500);
            for (int y = 0; y < image.height(); y += step) {
                const uchar *row = image.constScanLine(y);
                for (int x = 0; x < image.width(); x += step) {
                    ++bins[0][row[x * 3]]; ++bins[1][row[x * 3 + 1]]; ++bins[2][row[x * 3 + 2]];
                    ++total;
                }
            }
        }
        update();
    }
    /* share of samples with any channel at white, and with all three at black */
    QString summary() const
    {
        if (!total) return QString();
        double high = 0.0, low = 0.0;
        for (int c = 0; c < 3; ++c) { high = qMax(high, bins[c][255] / (double)total); low = qMax(low, bins[c][0] / (double)total); }
        return tr("clipped at white %1%, at black %2%").arg(high * 100.0, 0, 'f', 2).arg(low * 100.0, 0, 'f', 2);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.fillRect(rect(), QColor(26, 25, 23));
        if (!total) return;
        quint32 peak = 1;
        for (int c = 0; c < 3; ++c) for (int i = 1; i < 255; ++i) peak = qMax(peak, bins[c][i]);
        static const QColor ink[3] = {QColor(235, 104, 52, 150), QColor(120, 190, 120, 150), QColor(42, 120, 214, 150)};
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setCompositionMode(QPainter::CompositionMode_Plus);
        for (int c = 0; c < 3; ++c) {
            QPolygonF shape;
            shape << QPointF(0, height());
            for (int i = 0; i < 256; ++i) {
                double v = qMin(1.0, std::sqrt(bins[c][i] / (double)peak));   /* the root: the small bins stay visible */
                shape << QPointF(i * (width() - 1) / 255.0, height() - v * (height() - 2));
            }
            shape << QPointF(width(), height());
            p.setPen(Qt::NoPen);
            p.setBrush(ink[c]);
            p.drawPolygon(shape);
        }
    }

private:
    quint32 bins[3][256] = {};
    quint32 total = 0;
};

/* ---- one slider ------------------------------------------------------- */

struct Spec {
    const char *tab, *section, *key, *label;
    double lo, hi, step, rest;
    int decimals;
    const char *tip;
};

class ResetLabel : public QLabel {
    Q_OBJECT
public:
    using QLabel::QLabel;
signals:
    void doubleClicked();
protected:
    void mouseDoubleClickEvent(QMouseEvent *) override { emit doubleClicked(); }
};

class ParamRow : public QObject {
    Q_OBJECT
public:
    ParamRow(const Spec &spec, QGridLayout *grid, int row, QObject *parent)
        : QObject(parent), lo(spec.lo), step(spec.step), rest(spec.rest), key(spec.key)
    {
        label = new ResetLabel(QString::fromUtf8(spec.label));
        label->setToolTip(QString::fromUtf8(spec.tip) + tr("\n(double-click the name to put it back)"));
        slider = new QSlider(Qt::Horizontal);
        slider->setRange(0, (int)std::lround((spec.hi - spec.lo) / spec.step));
        slider->setToolTip(QString::fromUtf8(spec.tip));
        slider->setMinimumWidth(120);
        spin = new QDoubleSpinBox;
        spin->setRange(spec.lo, spec.hi);
        spin->setDecimals(spec.decimals);
        spin->setSingleStep(spec.step);
        spin->setKeyboardTracking(false);
        spin->setFixedWidth(78);
        grid->addWidget(label, row, 0);
        grid->addWidget(slider, row, 1);
        grid->addWidget(spin, row, 2);
        set(rest);
        connect(slider, &QSlider::valueChanged, this, [this](int i) {
            if (busy) return;
            busy = true;
            spin->setValue(lo + i * step);
            busy = false;
            emit changed();
        });
        connect(spin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) {
            if (busy) return;
            busy = true;
            slider->setValue((int)std::lround((v - lo) / step));
            busy = false;
            emit changed();
        });
        connect(label, &ResetLabel::doubleClicked, this, [this]() { if (value() != rest) { set(rest); emit changed(); } });
    }
    double value() const { return spin->value(); }
    /* without a signal: the caller decides what follows */
    void set(double v)
    {
        busy = true;
        spin->setValue(v);
        slider->setValue((int)std::lround((spin->value() - lo) / step));
        busy = false;
    }
    QByteArray text() const { return QByteArray::number(value(), 'g', 6); }
    void setEnabled(bool on) { label->setEnabled(on); slider->setEnabled(on); spin->setEnabled(on); }
    const double lo, step, rest;
    const QByteArray key;

signals:
    void changed();

private:
    ResetLabel *label;
    QSlider *slider;
    QDoubleSpinBox *spin;
    bool busy = false;
};

/* ---- the tone curve, with the equalizer's bands as handles ------------ */

class ToneGraph : public QWidget {
    Q_OBJECT
public:
    explicit ToneGraph(QWidget *parent = nullptr) : QWidget(parent) { setFixedHeight(210); setMouseTracking(true); }
    void setCurve(const Rendered &r)
    {
        ref = r.ref; live = r.live; limit = r.limit;
        memcpy(handles, r.handles, sizeof handles);
        have = r.curve;
        update();
    }
    /* the bands as the controls hold them, so a drag can start from them */
    void setBands(const double *gain_, const double *at_, const double *width_)
    {
        for (int i = 0; i < PJ_TONE_BANDS; ++i) { gain[i] = gain_[i]; at[i] = at_[i]; wide[i] = width_[i]; }
    }

signals:
    void bandMoved(int band, double gain, double at);
    void bandWidth(int band, double width);
    void bandFlattened(int band);

protected:
    static constexpr double X0 = -9.0, X1 = 2.5;
    QRectF plot() const { return QRectF(34, 8, width() - 44, height() - 34); }
    QPointF place(double x, double y) const
    {
        QRectF r = plot();
        return QPointF(r.left() + (x - X0) / (X1 - X0) * r.width(), r.bottom() - y * r.height());
    }
    int bandAt(const QPointF &pos) const
    {
        if (!have) return -1;
        for (int i = PJ_TONE_BANDS - 1; i >= 0; --i) {
            QPointF h = place(handles[i][0], handles[i][1]);
            if (QLineF(h, pos).length() <= 12.0) return i;
        }
        return -1;
    }
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        QRectF r = plot();
        p.fillRect(rect(), palette().window());
        p.fillRect(r, QColor(252, 252, 251));
        QFont small = font();
        small.setPointSizeF(qMax(6.5, small.pointSizeF() * 0.8));
        p.setFont(small);
        for (int s = -8; s <= 2; s += 2) {
            double x = place(s, 0).x();
            p.setPen(QPen(s == 0 ? QColor(150, 148, 140) : QColor(217, 216, 210), 1));
            p.drawLine(QPointF(x, r.top()), QPointF(x, r.bottom()));
            p.setPen(QColor(82, 81, 78));
            p.drawText(QRectF(x - 20, r.bottom() + 2, 40, 14), Qt::AlignHCenter | Qt::AlignTop, s > 0 ? QStringLiteral("+%1").arg(s) : QString::number(s));
        }
        p.setPen(QColor(82, 81, 78));
        p.drawText(QRectF(0, r.top() - 2, 30, 12), Qt::AlignRight, tr("white"));
        p.drawText(QRectF(0, r.bottom() - 10, 30, 12), Qt::AlignRight, tr("black"));
        p.drawText(QRectF(r.left(), height() - 14, r.width(), 14), Qt::AlignHCenter, tr("stops from middle gray, as in the file"));
        p.setPen(QPen(QColor(150, 148, 140), 1));
        p.setBrush(Qt::NoBrush);
        p.drawRect(r);
        if (!have) return;
        auto path = [&](const QVector<float> &v) {
            QPainterPath line;
            for (int i = 0; i < v.size(); ++i) {
                QPointF pt = place(X0 + (X1 - X0) * i / (v.size() - 1), v[i]);
                if (i) line.lineTo(pt); else line.moveTo(pt);
            }
            return line;
        };
        p.setPen(QPen(QColor(120, 118, 112), 1.2, Qt::DashLine));
        p.drawPath(path(ref));
        p.setPen(QPen(QColor(11, 11, 11), 2.0));
        p.drawPath(path(live));
        for (int i = 0; i < PJ_TONE_BANDS; ++i) {
            QPointF h = place(handles[i][0], handles[i][1]);
            double half = wide[i] / (X1 - X0) * r.width();
            p.setPen(QPen(QColor(11, 11, 11), 1));
            p.drawLine(QPointF(qMax(r.left(), h.x() - half), h.y()), QPointF(qMin(r.right(), h.x() + half), h.y()));
            p.setBrush(i == grabbed || i == hover ? QColor(255, 236, 200) : QColor(255, 255, 255));
            p.setPen(QPen(QColor(11, 11, 11), 1.4, gain[i] == 0.0 ? Qt::DashLine : Qt::SolidLine));
            p.drawEllipse(h, 8.5, 8.5);
            p.setPen(QColor(11, 11, 11));
            p.drawText(QRectF(h.x() - 9, h.y() - 9, 18, 18), Qt::AlignCenter, QString::number(i + 1));
        }
        if (limit < 0.999f) {
            p.setPen(QColor(150, 60, 20));
            p.drawText(r.adjusted(6, 4, -6, 0), Qt::AlignLeft | Qt::AlignTop, tr("held at %1%: too steep for its width").arg(qRound(limit * 100.0f)));
        }
    }
    void mousePressEvent(QMouseEvent *e) override
    {
        grabbed = bandAt(eventPos(e));
        if (grabbed < 0) return;
        start = eventPos(e);
        gain0 = gain[grabbed];
        at0 = at[grabbed];
        update();
    }
    void mouseMoveEvent(QMouseEvent *e) override
    {
        if (grabbed < 0) {
            int h = bandAt(eventPos(e));
            if (h != hover) { hover = h; setCursor(h >= 0 ? Qt::OpenHandCursor : Qt::ArrowCursor); update(); }
            return;
        }
        /* sideways moves the band along the scale of brightness; up and
         * down is gain at a fixed 28 pixels a stop, whatever the curve's
         * slope there, and never more than the band's width can carry */
        QPointF d = eventPos(e) - start;
        double a = qBound(-8.0, at0 + d.x() / plot().width() * (X1 - X0), 4.0);
        double cap = qMin(2.0, 1.48 * wide[grabbed]);
        double g = qBound(-cap, gain0 - d.y() / 28.0, cap);
        a = std::round(a * 10.0) / 10.0;
        g = std::round(g * 20.0) / 20.0;
        gain[grabbed] = g;
        at[grabbed] = a;
        emit bandMoved(grabbed, g, a);
    }
    void mouseReleaseEvent(QMouseEvent *) override { grabbed = -1; update(); }
    void mouseDoubleClickEvent(QMouseEvent *e) override
    {
        int b = bandAt(eventPos(e));
        if (b >= 0) emit bandFlattened(b);
    }
    void wheelEvent(QWheelEvent *e) override
    {
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
        int b = bandAt(e->position());
#else
        int b = bandAt(e->posF());
#endif
        if (b < 0) { e->ignore(); return; }
        double w = qBound(0.3, wide[b] * (e->angleDelta().y() > 0 ? 1.1 : 1.0 / 1.1), 3.0);
        wide[b] = std::round(w * 20.0) / 20.0;
        emit bandWidth(b, wide[b]);
        e->accept();
    }

private:
    QVector<float> ref, live;
    float handles[PJ_TONE_BANDS][2] = {};
    float limit = 1.0f;
    bool have = false;
    double gain[PJ_TONE_BANDS] = {0, 0, 0, 0}, at[PJ_TONE_BANDS] = {-4, -2, 0, 2}, wide[PJ_TONE_BANDS] = {1, 1, 1, 1};
    int grabbed = -1, hover = -1;
    QPointF start;
    double gain0 = 0.0, at0 = 0.0;
};

/* ---- the controls ------------------------------------------------------ */

#define TIP_TONE "Lift (+) or cut (-) in stops at this band's place on the scale of brightness."
#define TIP_AT "Where the band sits, in stops from middle gray after exposure."
#define TIP_WIDTH "How wide the band is, in stops. A gain too large for the width is held back."

static const Spec SPECS[] = {
    {"Look", "The look", "strength", "Strength", 0, 1, 0.01, 1, 2, "How much of the look: 0 is the picture as it came, 1 the full camera and film."},
    {"Look", "Exposure and development", "ev", "Exposure", -4, 4, 0.05, 0, 2, "Stops of light before the film: +1 doubles it. It moves every tone along the film's curve, so it changes contrast and color as well as brightness."},
    {"Look", "Exposure and development", "halation", "Halation", 0, 2, 0.05, 1, 2, "The glow around bright things: 0 off, 1 as the camera has it, 2 double."},
    {"Look", "Exposure and development", "age", "Age", 0, 1, 0.01, 0, 2, "Storage aging: fog, lost contrast, faded and drifting color."},
    {"Look", "Exposure and development", "edge", "Edge effects", 0, 2, 0.05, 0, 2, "Development edge effects: 1 a dilute developer, 2 stand development. Not on instant cameras."},
    {"Look", "Grain", "grainamount", "Grain amount", 0, 4, 0.05, 1, 2, "How much grain: 0 none, 1 as the camera, film and development give it, 2 double."},
    {"Look", "Grain", "grainsize", "Grain size", 0.5, 4, 0.05, 1, 2, "How coarse: 1 the camera's own, 2 twice the size at the same strength."},

    {"Light", "Color of the light", "temp", "Warm / cool", -2, 2, 0.01, 0, 2, "White balance: + warmer (red up, blue down), - cooler."},
    {"Light", "Color of the light", "tint", "Magenta / green", -1, 1, 0.01, 0, 2, "+ magenta, - green."},
    {"Light", "Color of the light", "red", "Red", -2, 2, 0.01, 0, 2, "More (+) or less (-) red light, in stops. Red, green and blue together are exposure, warm/cool and magenta/green by another name."},
    {"Light", "Color of the light", "green", "Green", -2, 2, 0.01, 0, 2, "More (+) or less (-) green light, in stops."},
    {"Light", "Color of the light", "blue", "Blue", -2, 2, 0.01, 0, 2, "More (+) or less (-) blue light, in stops."},
    {"Light", "Tone", "black", "Black point", -0.1, 0.1, 0.001, 0, 3, "+ crushes the darkest tones to black, - lifts them to a fog."},
    {"Light", "Tone", "shadows", "Shadows", -2, 2, 0.05, 0, 2, "+ lifts the tones under middle gray, - drops them."},
    {"Light", "Tone", "contrast", "Contrast", -1, 1, 0.01, 0, 2, "+ steepens, - flattens, turning about middle gray; colors kept."},
    {"Light", "Tone", "highlights", "Highlights (raw)", -1, 1, 0.05, 0, 2, "Raw files only: where the highlights start to roll off. - sooner and softer, + later and harder."},
    {"Light", "Tone", "recover", "Recover (raw)", 0, 1, 0.05, 0, 2, "Raw files only: rebuild clipped highlights from the channels that did not clip."},
    {"Light", "Graduated filter", "grad", "Grad", 0, 3, 0.05, 0, 2, "A graduated neutral-density filter: stops of darkening at the dark edge."},
    {"Light", "Graduated filter", "gradangle", "Grad angle", 0, 360, 1, 0, 0, "Its dark edge: 0 top, 90 right, 180 bottom, 270 left."},
    {"Light", "Graduated filter", "gradpos", "Grad position", -0.5, 0.5, 0.01, 0, 2, "Where it fades, as an offset from the middle of the frame."},
    {"Light", "Radial filter", "radial", "Radial", -2, 2, 0.05, 0, 2, "Stops inside a soft ellipse: + lights the subject, - darkens it."},
    {"Light", "Radial filter", "radialx", "Radial, across", -0.5, 0.5, 0.01, 0, 2, "The ellipse's center, left to right."},
    {"Light", "Radial filter", "radialy", "Radial, down", -0.5, 0.5, 0.01, 0, 2, "The ellipse's center, top to bottom."},
    {"Light", "Radial filter", "radialsize", "Radial size", 0, 1, 0.01, 0, 2, "Its radius as a share of the half-diagonal; 0 is the default 0.35."},

    {"Tone", "Band 1", "tone1", "1: gain", -2, 2, 0.05, 0, 2, TIP_TONE},
    {"Tone", "Band 1", "tone1at", "1: at", -8, 4, 0.1, -4, 1, TIP_AT},
    {"Tone", "Band 1", "tone1width", "1: width", 0.3, 3, 0.05, 1, 2, TIP_WIDTH},
    {"Tone", "Band 2", "tone2", "2: gain", -2, 2, 0.05, 0, 2, TIP_TONE},
    {"Tone", "Band 2", "tone2at", "2: at", -8, 4, 0.1, -2, 1, TIP_AT},
    {"Tone", "Band 2", "tone2width", "2: width", 0.3, 3, 0.05, 1, 2, TIP_WIDTH},
    {"Tone", "Band 3", "tone3", "3: gain", -2, 2, 0.05, 0, 2, TIP_TONE},
    {"Tone", "Band 3", "tone3at", "3: at", -8, 4, 0.1, 0, 1, TIP_AT},
    {"Tone", "Band 3", "tone3width", "3: width", 0.3, 3, 0.05, 1, 2, TIP_WIDTH},
    {"Tone", "Band 4", "tone4", "4: gain", -2, 2, 0.05, 0, 2, TIP_TONE},
    {"Tone", "Band 4", "tone4at", "4: at", -8, 4, 0.1, 2, 1, TIP_AT},
    {"Tone", "Band 4", "tone4width", "4: width", 0.3, 3, 0.05, 1, 2, TIP_WIDTH},

    {"Lens", "Correct the lens that took the picture", "distortion", "Distortion", -0.3, 0.3, 0.005, 0, 3, "+ straightens barrel distortion (lines bowing out), - pincushion."},
    {"Lens", "Correct the lens that took the picture", "devignette", "Lighten corners", 0, 2, 0.05, 0, 2, "Lift the corners by this many stops."},
    {"Lens", "Clean up", "sharpen", "Sharpen", 0, 2, 0.05, 0, 2, "Capture sharpening, for a soft raw file."},
    {"Lens", "Clean up", "denoise", "Color noise", 0, 3, 0.1, 0, 1, "Smooth color speckle, keeping detail."},

    {"Frame", "Straighten", "rotate", "Rotate", -15, 15, 0.1, 0, 1, "Degrees, + clockwise. The corners left outside come in black: trim them."},
    {"Frame", "Straighten", "keystonev", "Keystone, vertical", -1, 1, 0.01, 0, 2, "+ widens the top (a building leaning back), - the bottom."},
    {"Frame", "Straighten", "keystoneh", "Keystone, horizontal", -1, 1, 0.01, 0, 2, "+ widens the left edge, - the right."},
    {"Frame", "Trim (no trim while width or height is 0)", "trimx", "Left edge", 0, 1, 0.005, 0, 3, "Left edge of the part kept, as a share of the frame."},
    {"Frame", "Trim (no trim while width or height is 0)", "trimy", "Top edge", 0, 1, 0.005, 0, 3, "Top edge of the part kept."},
    {"Frame", "Trim (no trim while width or height is 0)", "trimw", "Width kept", 0, 1, 0.005, 0, 3, "Width of the part kept; 0 is no trim."},
    {"Frame", "Trim (no trim while width or height is 0)", "trimh", "Height kept", 0, 1, 0.005, 0, 3, "Height of the part kept; 0 is no trim."},
};

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    MainWindow()
    {
        qRegisterMetaType<SourcePtr>("SourcePtr");
        qRegisterMetaType<Rendered>("Rendered");
        setWindowTitle(QStringLiteral("polajuice"));
        setAcceptDrops(true);
        buildCenter();
        buildControls();
        buildActions();
        connect(&engine, &Engine::loaded, this, &MainWindow::onLoaded);
        connect(&engine, &Engine::rendered, this, &MainWindow::onRendered);
        connect(&engine, &Engine::exported, this, [this](const QString &path, const QString &error) {
            busy(false);
            if (error.isEmpty()) say(tr("wrote %1").arg(QDir::toNativeSeparators(path)));
            else complain(tr("could not export: %1").arg(error));
            emit exportFinished(error.isEmpty());
        });
        connect(&engine, &Engine::batchProgress, this, [this](int done, int total, const QString &name) {
            if (progress) { progress->setMaximum(total); progress->setValue(done); progress->setLabelText(tr("%1 (%2 of %3)").arg(name).arg(done + 1).arg(total)); }
        });
        connect(&engine, &Engine::batchDone, this, &MainWindow::onBatchDone);
        connect(&engine, &Engine::fullReady, this, &MainWindow::onFull);
        connect(&engine, &Engine::cellReady, this, &MainWindow::onCell);
        loupeTimer.setSingleShot(true);
        loupeTimer.setInterval(450);
        /* a full-size render holds the preview up while it runs, so it is
         * made only while the pointer is on the picture to look through it */
        connect(&loupeTimer, &QTimer::timeout, this, [this]() { if (view->loupeOn() && view->pointerInside()) requestFull(view->shownKind()); });
        renderTimer.setSingleShot(true);
        renderTimer.setInterval(60);
        connect(&renderTimer, &QTimer::timeout, this, &MainWindow::render);
        undoTimer.setSingleShot(true);
        undoTimer.setInterval(350);
        connect(&undoTimer, &QTimer::timeout, this, &MainWindow::undoCommit);
        engine.start();
        cameraChanged();
        lensChanged();
        undoStack << stateText();
        undoIndex = 0;
        refreshUndo();
        resize(1280, 820);
        QSettings settings;
        quality = settings.value(QStringLiteral("quality"), 92).toInt();
    }
    ~MainWindow() override { engine.stop(); }

    void open(const QString &path)
    {
        QFileInfo info(path);
        if (info.isDir()) { openFolder(info.absoluteFilePath()); return; }
        if (!info.exists()) { complain(tr("no such file: %1").arg(path)); return; }
        say(tr("opening %1 ...").arg(info.fileName()));
        busy(true);
        Job job;
        job.kind = Job::Load;
        job.path = info.absoluteFilePath();
        engine.post(job);
    }

    /* the look, as the recipe's pairs */
    Params params() const
    {
        Params p;
        auto add = [&p](const char *key, const QByteArray &value) { p << Pair(key, value); };
        add("camera", camera->currentData().toByteArray());
        add("film", film->currentData().toByteArray());
        add("print", print->currentData().toByteArray());
        add("filter", filter->currentData().toByteArray());
        add("strength", rows["strength"]->text());
        add("develop", develop->currentText().trimmed().toLatin1());
        add("age", rows["age"]->text());
        add("grain", grain->currentData().toByteArray());
        add("edge", rows["edge"]->text());
        add("ev", rows["ev"]->text());
        add("halation", rows["halation"]->text());
        add("seed", seed->text().isEmpty() ? QByteArray("42") : seed->text().toLatin1());
        add("crop", crop->currentData().toByteArray());
        size_t count = 0;
        const PjSceneKey *keys = pj_scene_keys(&count);
        for (size_t i = 0; i < count; ++i) {
            const QByteArray key(keys[i].key);
            if (key == "glass") add("glass", glass->currentData().toByteArray());
            else if (key == "aperture") add("aperture", aperture->currentData().toByteArray());
            else if (rows.contains(key)) add(keys[i].key, rows[key]->text());
        }
        return p;
    }

    QString stateText() const
    {
        QString text = QStringLiteral("# polajuice recipe 1\n");
        const Params list = params();
        for (const Pair &p : list) text += QString::fromLatin1(p.first) + QLatin1Char('=') + QString::fromUtf8(p.second) + QLatin1Char('\n');
        return text;
    }

    /* a recipe into the controls; what it does not say is left alone,
     * unless it is a whole recipe, which says everything */
    QString applyRecipe(const QString &text)
    {
        QMap<QByteArray, QByteArray> r;
        const QStringList lines = text.split(QLatin1Char('\n'));
        for (const QString &line : lines) {
            if (line.startsWith(QLatin1Char('#'))) continue;
            int eq = line.indexOf(QLatin1Char('='));
            if (eq > 0) r.insert(line.left(eq).trimmed().toLatin1(), line.mid(eq + 1).trimmed().toUtf8());
        }
        if (r.isEmpty()) return tr("no recipe in that file");
        QStringList notes;
        const bool whole = r.contains("camera");
        loading = true;
        if (whole) {
            int i = camera->findData(r.value("camera"));
            if (i >= 0) camera->setCurrentIndex(i);
            else notes << tr("camera '%1' is not one this engine has").arg(QString::fromUtf8(r.value("camera")));
            cameraChanged();
        }
        auto pick = [&](QComboBox *box, const char *key, const QString &what) {
            if (!r.contains(key)) return;
            int i = box->findData(r.value(key));
            if (i >= 0) box->setCurrentIndex(i);
            else { box->setCurrentIndex(0); notes << tr("%1 '%2' is not available here").arg(what, QString::fromUtf8(r.value(key))); }
        };
        pick(film, "film", tr("film"));
        pick(print, "print", tr("print stock"));
        pick(filter, "filter", tr("filter"));
        pick(grain, "grain", tr("grain model"));
        pick(crop, "crop", tr("crop"));
        if (r.contains("develop")) develop->setCurrentText(QString::fromLatin1(r.value("develop")));
        if (r.contains("seed")) seed->setText(QString::fromLatin1(r.value("seed")));
        if (r.contains("glass") || whole) {
            int i = glass->findData(r.value("glass", "none"));
            if (i < 0) { i = 0; notes << tr("lens '%1' is not one this engine knows").arg(QString::fromUtf8(r.value("glass"))); }
            glass->setCurrentIndex(i);
            lensChanged();
        }
        if (r.contains("aperture") || whole) setAperture(r.value("aperture", "0").toDouble());
        for (auto it = rows.constBegin(); it != rows.constEnd(); ++it) {
            if (r.contains(it.key())) it.value()->set(r.value(it.key()).toDouble());
            else if (whole) it.value()->set(it.value()->rest);     /* from before that key existed */
        }
        loading = false;
        syncLens();
        changed();
        return notes.join(QStringLiteral("; "));
    }

    bool selftest();
    void renderTo(const QString &out);
    void exercise();
    int phase = 0;
    void screenshotAfterRender(const QString &out, const QString &show) { shotPath = out; demo = show; failFast = true; }

signals:
    void firstRender();
    void renderDone();
    void exportFinished(bool ok);
    void batchFinished(int written, int failed);
    void fullDone(int kind);
    void sheetDone();

protected:
    void dragEnterEvent(QDragEnterEvent *e) override { if (e->mimeData()->hasUrls()) e->acceptProposedAction(); }
    void dropEvent(QDropEvent *e) override
    {
        const QList<QUrl> urls = e->mimeData()->urls();
        if (!urls.isEmpty() && urls.first().isLocalFile()) open(urls.first().toLocalFile());
    }
    void keyPressEvent(QKeyEvent *e) override
    {
        if (e->key() == Qt::Key_Backslash && !e->isAutoRepeat()) view->holdOriginal(true);
        else if (e->key() == Qt::Key_Escape && stack->currentWidget() == sheet) closeSheet();
        else QMainWindow::keyPressEvent(e);
    }
    void keyReleaseEvent(QKeyEvent *e) override
    {
        if (e->key() == Qt::Key_Backslash && !e->isAutoRepeat()) view->holdOriginal(false);
        else QMainWindow::keyReleaseEvent(e);
    }

private:
    /* ---- building the window ---- */
    void buildCenter()
    {
        QWidget *center = new QWidget;
        QVBoxLayout *column = new QVBoxLayout(center);
        column->setContentsMargins(0, 0, 0, 0);
        column->setSpacing(0);
        view = new ImageView;
        sheet = new SheetView;
        stack = new QStackedWidget;
        stack->addWidget(view);
        stack->addWidget(sheet);
        column->addWidget(stack, 1);
        connect(view, &ImageView::loupeWants, this, [this](int kind) { requestFull((Kind)kind); });
        connect(sheet, &SheetView::taken, this, &MainWindow::takeCell);
        connect(sheet, &SheetView::closed, this, [this]() { closeSheet(); });
        strip = new QListWidget;
        strip->setViewMode(QListView::IconMode);
        strip->setFlow(QListView::LeftToRight);
        strip->setWrapping(false);
        strip->setIconSize(QSize(96, 64));
        strip->setFixedHeight(104);
        strip->setMovement(QListView::Static);
        strip->setUniformItemSizes(true);
        strip->hide();
        column->addWidget(strip);
        setCentralWidget(center);
        connect(view, &ImageView::dropped, this, &MainWindow::open);
        connect(view, &ImageView::resized, this, [this]() { if (source && !view->actualSize()) schedule(); });
        connect(strip, &QListWidget::itemActivated, this, [this](QListWidgetItem *item) { open(item->data(Qt::UserRole).toString()); });
        connect(strip, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) { open(item->data(Qt::UserRole).toString()); });
        thumbTimer.setInterval(0);
        connect(&thumbTimer, &QTimer::timeout, this, &MainWindow::nextThumb);
        statusBar()->addPermanentWidget(timing = new QLabel);
    }

    QComboBox *combo(QFormLayout *form, const QString &label, const QString &tip)
    {
        QComboBox *box = new QComboBox;
        box->setToolTip(tip);
        box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        box->setMinimumContentsLength(18);
        form->addRow(label, box);
        connect(box, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() { changed(); });
        return box;
    }

    void buildControls()
    {
        loading = true;                  /* menus fill before the sliders exist */
        QDockWidget *dock = new QDockWidget(tr("The look"), this);
        dock->setObjectName(QStringLiteral("look"));
        dock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);
        QWidget *panel = new QWidget;
        QVBoxLayout *column = new QVBoxLayout(panel);
        column->setContentsMargins(6, 6, 6, 6);
        histogram = new Histogram;
        column->addWidget(histogram);
        clipping = new QLabel;
        quiet(clipping);
        column->addWidget(clipping);
        tabs = new QTabWidget;
        column->addWidget(tabs, 1);
        dock->setWidget(panel);
        addDockWidget(Qt::LeftDockWidgetArea, dock);

        /* the tabs, in the order the light meets them */
        static const char *names[] = {"Look", "Light", "Tone", "Lens", "Frame"};
        QMap<QByteArray, QVBoxLayout *> pages;
        for (const char *name : names) {
            QScrollArea *scroll = new QScrollArea;
            scroll->setWidgetResizable(true);
            scroll->setFrameShape(QFrame::NoFrame);
            QWidget *page = new QWidget;
            QVBoxLayout *v = new QVBoxLayout(page);
            v->setContentsMargins(4, 8, 4, 8);
            scroll->setWidget(page);
            tabs->addTab(scroll, tr(name));
            pages.insert(name, v);
        }

        /* Look: the camera and what goes in it */
        {
            QGroupBox *box = new QGroupBox(tr("Camera and film"));
            QFormLayout *form = new QFormLayout(box);
            camera = combo(form, tr("Camera"), tr("The camera: its format, optics, grain and process."));
            for (size_t i = 0; i < pj_preset_count(); ++i) {
                const char *name = pj_preset_name(i);
                camera->addItem(QString::fromLatin1(name), QByteArray(name));
                camera->setItemData((int)i, QString::fromUtf8(pj_preset_description(name)), Qt::ToolTipRole);
            }
            cameraNote = new QLabel;
            cameraNote->setWordWrap(true);
            quiet(cameraNote, true);
            form->addRow(cameraNote);
            film = combo(form, tr("Film"), tr("The film stock: its color and tone. The list is the stocks this camera takes."));
            print = combo(form, tr("Print stock"), tr("A print or scan stock applied after the film."));
            crop = combo(form, tr("Format"), tr("Cut the camera's own frame shape from the middle, or keep the whole picture."));
            crop->addItem(tr("the camera's frame"), QByteArray("camera"));
            crop->addItem(tr("the whole picture"), QByteArray("full"));
            pages["Look"]->addWidget(box);
            disconnect(camera, QOverload<int>::of(&QComboBox::currentIndexChanged), this, nullptr);
            connect(camera, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() { if (!loading) { cameraChanged(); changed(); } });
        }

        /* the sliders, section by section, from the table */
        QMap<QByteArray, QGridLayout *> grids;
        QMap<QByteArray, QFormLayout *> forms;
        auto section = [&](const char *tab, const char *name) -> QGridLayout * {
            const QByteArray id = QByteArray(tab) + '/' + name;
            if (grids.contains(id)) return grids[id];
            QGroupBox *box = new QGroupBox(tr(name));
            QVBoxLayout *v = new QVBoxLayout(box);
            QFormLayout *form = new QFormLayout;
            QGridLayout *grid = new QGridLayout;
            grid->setColumnStretch(1, 1);
            v->addLayout(form);
            v->addLayout(grid);
            pages[tab]->addWidget(box);
            grids.insert(id, grid);
            forms.insert(id, form);
            return grid;
        };

        /* Tone: the graph first */
        {
            QGroupBox *box = new QGroupBox(tr("Tone curve"));
            QVBoxLayout *v = new QVBoxLayout(box);
            graph = new ToneGraph;
            v->addWidget(graph);
            QLabel *how = new QLabel(tr("Drag a numbered handle: sideways moves the band, up and down lifts or cuts. Scroll on it for width, double-click to flatten it. The dashed line is the film alone."));
            how->setWordWrap(true);
            quiet(how);
            v->addWidget(how);
            QPushButton *flat = new QPushButton(tr("Flatten all"));
            v->addWidget(flat, 0, Qt::AlignLeft);
            pages["Tone"]->addWidget(box);
            connect(flat, &QPushButton::clicked, this, [this]() {
                for (int i = 1; i <= PJ_TONE_BANDS; ++i) {
                    rows[band("tone%1", i)]->set(0);
                    rows[band("tone%1at", i)]->set(rows[band("tone%1at", i)]->rest);
                    rows[band("tone%1width", i)]->set(1);
                }
                changed();
            });
            connect(graph, &ToneGraph::bandMoved, this, [this](int b, double g, double a) {
                rows[band("tone%1", b + 1)]->set(g);
                rows[band("tone%1at", b + 1)]->set(a);
                changed();
            });
            connect(graph, &ToneGraph::bandWidth, this, [this](int b, double w) { rows[band("tone%1width", b + 1)]->set(w); changed(); });
            connect(graph, &ToneGraph::bandFlattened, this, [this](int b) { rows[band("tone%1", b + 1)]->set(0); changed(); });
        }

        /* Lens: the real lens first */
        {
            QGroupBox *box = new QGroupBox(tr("A real lens"));
            QFormLayout *form = new QFormLayout(box);
            glass = combo(form, tr("Lens"), tr("Take the picture through a real lens. It brings its distortion, dark corners, softness toward the edges, glow, swirl, color fringes, flare and cast, and takes the place of the camera's own lens."));
            glass->addItem(tr("the camera's own"), QByteArray("none"));
            static const char *kinds[][2] = {{"slr", "SLR lenses"}, {"rangefinder", "Rangefinder lenses"}, {"toy", "Toy cameras"},
                                             {"cctv", "Television (C-mount) lenses"}, {"projector", "Projection lenses"}};
            for (auto &kind : kinds) {
                bool any = false;
                for (size_t i = 0; i < pj_glass_count(); ++i) {
                    const PjGlassInfo *g = pj_glass_at(i);
                    if (strcmp(g->kind, kind[0])) continue;
                    if (!any) {
                        glass->insertSeparator(glass->count());
                        glass->addItem(tr(kind[1]));
                        if (QStandardItemModel *m = qobject_cast<QStandardItemModel *>(glass->model())) {
                            QStandardItem *head = m->item(glass->count() - 1);
                            head->setFlags(head->flags() & ~(Qt::ItemIsSelectable | Qt::ItemIsEnabled));
                            QFont f = head->font(); f.setBold(true); head->setFont(f);
                        }
                        any = true;
                    }
                    glass->addItem(QStringLiteral("%1  (%2)").arg(QString::fromUtf8(g->name)).arg(QLatin1Char(g->grade)), QByteArray(g->id));
                    glass->setItemData(glass->count() - 1, QString::fromUtf8(g->note), Qt::ToolTipRole);
                }
            }
            aperture = combo(form, tr("Aperture"), tr("The f-number the lens is set to. Wide open is where a lens has the most character; each stop down clears the glow and the corners. A projection lens has one aperture."));
            lensNote = new QLabel;
            lensNote->setWordWrap(true);
            quiet(lensNote, true);
            form->addRow(lensNote);
            pages["Lens"]->addWidget(box);
            disconnect(glass, QOverload<int>::of(&QComboBox::currentIndexChanged), this, nullptr);
            connect(glass, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() { if (!loading) { lensChanged(); changed(); } });
        }

        int rowOf[64] = {0};
        QList<QByteArray> sections;
        for (const Spec &spec : SPECS) {
            QGridLayout *grid = section(spec.tab, spec.section);
            const QByteArray id = QByteArray(spec.tab) + '/' + spec.section;
            if (!sections.contains(id)) sections << id;
            int &row = rowOf[sections.indexOf(id)];
            ParamRow *r = new ParamRow(spec, grid, row++, this);
            rows.insert(spec.key, r);
            connect(r, &ParamRow::changed, this, [this]() { changed(); });
        }
        /* a key the engine has grown that this table does not know yet
         * still gets a slider, from the engine's own range */
        {
            size_t count = 0;
            const PjSceneKey *keys = pj_scene_keys(&count);
            for (size_t i = 0; i < count; ++i) {
                const QByteArray key(keys[i].key);
                if (rows.contains(key) || key == "glass" || key == "aperture") continue;
                extra.push_back(Spec{"Frame", "More", keys[i].key, keys[i].key, keys[i].lo, keys[i].hi,
                                     (keys[i].hi - keys[i].lo) / 200.0, keys[i].neutral, 3, "A control of the engine this window has no name for yet."});
            }
            int row = 0;
            for (const Spec &spec : extra) {
                ParamRow *r = new ParamRow(spec, section(spec.tab, spec.section), row++, this);
                rows.insert(spec.key, r);
                connect(r, &ParamRow::changed, this, [this]() { changed(); });
            }
        }

        /* the menus that sit with the sliders */
        filter = combo(forms["Light/Color of the light"], tr("Filter on the lens"), tr("A colored filter: lightens its own color, darkens the opposite. Made for black-and-white (orange or red for dark skies)."));
        static const char *filters[] = {"none", "yellow", "orange", "red", "green", "blue"};
        for (const char *f : filters) filter->addItem(tr(f), QByteArray(f));
        develop = new QComboBox;
        develop->setEditable(true);
        develop->addItems({QStringLiteral("normal"), QStringLiteral("push+1"), QStringLiteral("push+2"), QStringLiteral("push+3"),
                           QStringLiteral("pull-1"), QStringLiteral("pull-2"), QStringLiteral("cross"), QStringLiteral("cross+1")});
        develop->setToolTip(tr("normal; push+N or pull-N in stops (push+1.5 is fine); cross: slide film in negative chemistry. A push is film shot N stops under and developed longer: more contrast, saturation and grain at the same brightness."));
        forms["Look/Exposure and development"]->addRow(tr("Development"), develop);
        connect(develop, &QComboBox::currentTextChanged, this, [this]() { changed(); });
        grain = combo(forms["Look/Grain"], tr("Grain model"), tr("classic: grain laid over the picture. silver: grain formed from exposure inside the film, coarse in shadows, fine in highlights."));
        grain->addItem(tr("classic"), QByteArray("classic"));
        grain->addItem(tr("silver"), QByteArray("silver"));
        seed = new QLineEdit(QStringLiteral("42"));
        seed->setValidator(new QRegularExpressionValidator(QRegularExpression(QStringLiteral("\\d{1,19}")), seed));
        seed->setToolTip(tr("The grain's pattern: the same seed gives the same picture to the byte."));
        forms["Look/Grain"]->addRow(tr("Seed"), seed);
        connect(seed, &QLineEdit::editingFinished, this, [this]() { changed(); });
        for (QVBoxLayout *v : pages) v->addStretch(1);
        loading = false;
    }

    void buildActions()
    {
        QToolBar *bar = addToolBar(tr("Main"));
        bar->setObjectName(QStringLiteral("main"));
        bar->setMovable(false);
        QMenu *fileMenu = menuBar()->addMenu(tr("&File"));
        QMenu *editMenu = menuBar()->addMenu(tr("&Edit"));
        QMenu *viewMenu = menuBar()->addMenu(tr("&View"));
        QMenu *helpMenu = menuBar()->addMenu(tr("&Help"));
        auto act = [this](QMenu *menu, const QString &text, const QKeySequence &key, const QString &tip, std::function<void()> fn) {
            QAction *a = menu->addAction(text);
            if (!key.isEmpty()) a->setShortcut(key);
            a->setToolTip(tip + (key.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(key.toString(QKeySequence::NativeText))));
            a->setStatusTip(tip);
            connect(a, &QAction::triggered, this, fn);
            return a;
        };
        QAction *openAct = act(fileMenu, tr("&Open…"), QKeySequence::Open, tr("Open a photograph: JPEG, PNG, a raw .nef or .dng, HEIC"), [this]() {
            QString path = QFileDialog::getOpenFileName(this, tr("Open a photograph"), lastDir(),
                tr("Photographs (*.jpg *.jpeg *.png *.nef *.dng *.ppm *.heic *.heif *.tif *.tiff);;All files (*)"));
            if (!path.isEmpty()) open(path);
        });
        QAction *folderAct = act(fileMenu, tr("Open &folder…"), QKeySequence(tr("Ctrl+Shift+O")), tr("Show a folder's photographs in a strip under the picture"), [this]() {
            QString dir = QFileDialog::getExistingDirectory(this, tr("Open a folder"), lastDir());
            if (!dir.isEmpty()) openFolder(dir);
        });
        fileMenu->addSeparator();
        exportAct = act(fileMenu, tr("&Export…"), QKeySequence(tr("Ctrl+E")), tr("Render at full size and save, recipe embedded"), [this]() { exportAs(); });
        batchAct = act(fileMenu, tr("&Apply to folder…"), QKeySequence(), tr("Apply this look to every photograph of a folder, each written beside its source as NAME_CAMERA.jpg"), [this]() { batch(); });
        act(fileMenu, tr("JPEG &quality…"), QKeySequence(), tr("The quality of exported JPEGs, 1 to 100 (92 by default)"), [this]() {
            bool ok = false;
            int q = QInputDialog::getInt(this, tr("JPEG quality"), tr("Quality of exported JPEGs (1 to 100):"), quality, 1, 100, 1, &ok);
            if (ok) { quality = q; QSettings().setValue(QStringLiteral("quality"), q); }
        });
        fileMenu->addSeparator();
        QAction *loadAct = act(fileMenu, tr("&Load recipe…"), QKeySequence(tr("Ctrl+L")), tr("Take the look from a recipe file, or from any JPEG polajuice rendered"), [this]() { loadRecipe(); });
        QAction *saveAct = act(fileMenu, tr("&Save recipe…"), QKeySequence(tr("Ctrl+S")), tr("Write the look as a recipe file, for the command line or another day"), [this]() { saveRecipe(); });
        fileMenu->addSeparator();
        act(fileMenu, tr("&Quit"), QKeySequence::Quit, tr("Close the window"), [this]() { close(); });

        undoAct = act(editMenu, tr("&Undo"), QKeySequence::Undo, tr("Undo"), [this]() { undoGo(-1); });
        redoAct = act(editMenu, tr("&Redo"), QKeySequence::Redo, tr("Redo"), [this]() { undoGo(1); });
        editMenu->addSeparator();
        act(editMenu, tr("&Reset the look"), QKeySequence(), tr("Every control back to rest, the camera kept"), [this]() {
            applyRecipe(QStringLiteral("camera=%1\n").arg(QString::fromLatin1(camera->currentData().toByteArray())));
        });
        QAction *copyAct = act(editMenu, tr("&Copy the command"), QKeySequence(tr("Ctrl+Shift+C")), tr("Copy the polajuice command line that makes this picture"), [this]() {
            QApplication::clipboard()->setText(commandLine());
            say(tr("copied: %1").arg(commandLine()));
        });
        act(editMenu, tr("Show the &recipe"), QKeySequence(), tr("The look as text"), [this]() {
            QMessageBox box(this);
            box.setWindowTitle(tr("Recipe"));
            box.setText(tr("The look as a recipe. \"Save recipe\" writes it to a file; any JPEG exported from here carries it."));
            box.setDetailedText((lastRecipe.isEmpty() ? stateText() : lastRecipe) + QStringLiteral("\n") + commandLine());
            box.exec();
        });

        /* what is on view: the file, a pinned look, or the look being made */
        QActionGroup *shownGroup = new QActionGroup(this);
        shownAct[Original] = act(viewMenu, tr("&Original"), QKeySequence(), tr("Show the file as it came (or hold the \\ key)"), [this]() { setShown(Original); });
        shownAct[Pinned] = act(viewMenu, tr("&A"), QKeySequence(Qt::Key_A), tr("Show A, the look you pinned; press again for the current one"), [this]() { setShown(view->shownKind() == Pinned ? Current : Pinned); });
        shownAct[Current] = act(viewMenu, tr("&Current"), QKeySequence(), tr("Show the look as the controls have it"), [this]() { setShown(Current); });
        for (QAction *a : shownAct) { a->setCheckable(true); shownGroup->addAction(a); }
        shownAct[Current]->setChecked(true);
        shownAct[Pinned]->setEnabled(false);
        pinAct = act(viewMenu, tr("&Pin as A"), QKeySequence(Qt::Key_P), tr("Keep the current picture and its look as A, then change things and compare: A shows it, the wipe lays it beside the new one"), [this]() { pin(); });
        takeAct = act(viewMenu, tr("Take A's &look"), QKeySequence(), tr("Put the controls back to the look pinned as A"), [this]() {
            if (pinnedRecipe.isEmpty()) return;
            applyRecipe(pinnedRecipe);
            undoCommit();
            setShown(Current);
            say(tr("the controls are A's look again"));
        });
        takeAct->setEnabled(false);
        viewMenu->addSeparator();
        wipeAct = act(viewMenu, tr("&Wipe"), QKeySequence(Qt::Key_W), tr("Two pictures under a divider you drag, lined up on the photograph even when one is cropped, bordered or straightened"), [this]() {
            view->setWipe(wipeAct->isChecked());
            if (wipeAct->isChecked()) say(tr("wipe: %1 left, %2 right — drag across the picture").arg(ImageView::kindName(view->leftKind()), ImageView::kindName(view->shownKind())));
        });
        wipeAct->setCheckable(true);
        QMenu *againstMenu = viewMenu->addMenu(tr("Wipe a&gainst"));
        QActionGroup *againstGroup = new QActionGroup(this);
        static const char *againstNames[3] = {"the original", "A", "the current look"};
        for (int k = 0; k < 3; ++k) {
            againstAct[k] = againstMenu->addAction(tr(againstNames[k]));
            againstAct[k]->setCheckable(true);
            againstGroup->addAction(againstAct[k]);
            connect(againstAct[k], &QAction::triggered, this, [this, k]() { view->setWipeAgainst((Kind)k); });
        }
        againstAct[Original]->setChecked(true);
        againstAct[Pinned]->setEnabled(false);
        loupeAct = act(viewMenu, tr("&Loupe"), QKeySequence(Qt::Key_L), tr("A magnifier under the pointer showing the full-size render, one pixel to one: grain and sharpness without leaving the fitted view"), [this]() {
            view->setLoupe(loupeAct->isChecked());
            if (loupeAct->isChecked() && source) { requestFull(view->shownKind()); say(tr("loupe: move the pointer over the picture")); }
        });
        loupeAct->setCheckable(true);
        actualAct = act(viewMenu, tr("Actual &size (1:1)"), QKeySequence(tr("Ctrl+1")), tr("One picture pixel to one screen pixel, rendered at full size. Drag to move about"), [this]() {
            view->setActualSize(actualAct->isChecked());
            schedule();
        });
        actualAct->setCheckable(true);
        viewMenu->addSeparator();
        bracketAct = act(viewMenu, tr("&Bracket"), QKeySequence(Qt::Key_B), tr("Small renders stepping one control - or every film, or every lens - in a grid; click one to take it"), [this]() {
            if (stack->currentWidget() == sheet) closeSheet(); else runBracket(axis->currentData().toByteArray());
        });
        axis = new QComboBox;
        axis->setToolTip(tr("What the bracket steps"));
        static const char *axes[][2] = {
            {"ev", "exposure"}, {"develop", "development"}, {"strength", "strength"}, {"age", "age"}, {"halation", "halation"},
            {"edge", "edge effects"}, {"temp", "warm / cool"}, {"shadows", "shadows"}, {"contrast", "contrast"}, {"grad", "grad filter"},
            {"radial", "radial filter"}, {"rotate", "straighten"}, {"distortion", "distortion"}, {"sharpen", "sharpen"},
            {"keystonev", "keystone"}, {"grainamount", "grain amount"}, {"grainsize", "grain size"},
            {"aperture", "aperture (of the real lens)"}, {"glass", "real lenses (contact sheet)"}, {"film", "film stocks (contact sheet)"}};
        for (auto &a : axes) axis->addItem(tr(a[1]), QByteArray(a[0]));

        /* looks kept by name: files in looks/ beside the pictures, which
         * is where 'polajuice serve' keeps and finds them too */
        QMenu *looksMenu = menuBar()->insertMenu(helpMenu->menuAction(), new QMenu(tr("&Looks"), this))->menu();
        connect(looksMenu, &QMenu::aboutToShow, this, [this, looksMenu]() {
            looksMenu->clear();
            QAction *keep = looksMenu->addAction(tr("&Keep this look…\tCtrl+K"));
            connect(keep, &QAction::triggered, this, [this]() { keepLookDialog(); });
            const QStringList names = keptLooks();
            looksMenu->addSeparator();
            for (const QString &name : names) connect(looksMenu->addAction(name), &QAction::triggered, this, [this, name]() { applyLook(name); });
            if (names.isEmpty()) looksMenu->addAction(tr("(no looks kept here yet)"))->setEnabled(false);
            else {
                looksMenu->addSeparator();
                QMenu *del = looksMenu->addMenu(tr("&Delete a kept look"));
                for (const QString &name : names) connect(del->addAction(name), &QAction::triggered, this, [this, name]() {
                    if (QFile::remove(QDir(looksDir()).filePath(name + QStringLiteral(".recipe")))) say(tr("deleted the look '%1'").arg(name));
                });
            }
            looksMenu->addSeparator();
            looksMenu->addAction(tr("kept in %1").arg(QDir::toNativeSeparators(looksDir())))->setEnabled(false);
        });
        QShortcut *keepKey = new QShortcut(QKeySequence(tr("Ctrl+K")), this);
        connect(keepKey, &QShortcut::activated, this, [this]() { keepLookDialog(); });

        act(helpMenu, tr("The &guide"), QKeySequence::HelpContents, tr("Open the guide"), [this]() {
            char buf[4096];
            const QString web = QString::fromUtf8(asset_dir("POLAJUICE_WEB", "web", "./web", buf, sizeof buf));
            const QStringList tries = {QDir(web).filePath(QStringLiteral("../doc/GUIDE.pdf")), QDir(web).filePath(QStringLiteral("../docs/GUIDE.pdf")),
                                       QStringLiteral("docs/GUIDE.pdf")};
            for (const QString &t : tries) if (QFile::exists(t)) { QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(t).absoluteFilePath())); return; }
            QDesktopServices::openUrl(QUrl(QStringLiteral("https://github.com/micomrkaic/polajuice/blob/main/docs/GUIDE.md")));
        });
        act(helpMenu, tr("&About"), QKeySequence(), tr("About polajuice"), [this]() {
            QMessageBox::about(this, tr("About polajuice"),
                tr("<b>polajuice %1</b><p>A film-process emulator: a camera, a film, a development, and now a lens.</p>"
                   "<p>This window, the command line, the page and the movie tool share one engine, so a look made here is the same look everywhere. "
                   "Rendering on %2 threads.</p><p>Films are found in: %3</p>")
                    .arg(QString::fromLatin1(pj_version_string())).arg(pj_thread_count()).arg(QDir::toNativeSeparators(QString::fromUtf8(film_library_root()))));
        });

        bar->addAction(openAct);
        bar->addAction(folderAct);
        bar->addSeparator();
        bar->addAction(undoAct);
        bar->addAction(redoAct);
        bar->addSeparator();
        bar->addAction(shownAct[Original]);
        bar->addAction(shownAct[Pinned]);
        bar->addAction(shownAct[Current]);
        bar->addAction(pinAct);
        bar->addSeparator();
        bar->addAction(wipeAct);
        bar->addAction(loupeAct);
        bar->addAction(actualAct);
        bar->addSeparator();
        bar->addWidget(axis);
        bar->addAction(bracketAct);
        bar->addSeparator();
        (void)loadAct; (void)saveAct; (void)copyAct;     /* in the menus: the bar is for the picture */
        bar->addAction(exportAct);
        bar->addAction(batchAct);
        bar->setToolButtonStyle(Qt::ToolButtonTextOnly);
        exportAct->setEnabled(false);
    }

    static QByteArray band(const char *pattern, int i) { return QString::fromLatin1(pattern).arg(i).toLatin1(); }

    /* ---- what follows a change ---- */
    void changed()
    {
        if (loading) return;
        syncLens();
        double g[PJ_TONE_BANDS], a[PJ_TONE_BANDS], w[PJ_TONE_BANDS];
        for (int i = 0; i < PJ_TONE_BANDS; ++i) {
            g[i] = rows[band("tone%1", i + 1)]->value();
            a[i] = rows[band("tone%1at", i + 1)]->value();
            w[i] = rows[band("tone%1width", i + 1)]->value();
        }
        graph->setBands(g, a, w);
        schedule();
        if (!undoing) undoTimer.start();
    }
    void schedule() { if (source) renderTimer.start(); }

    void render()
    {
        if (!source) return;
        Job job;
        job.kind = Job::Render;
        job.source = source;
        job.params = params();
        job.generation = ++generation;
        if (view->actualSize()) job.maxDim = 0;
        else {
            /* as many pixels as the view shows, in steps, so resizing
             * the window does not rebuild the preview at every pixel */
            const qreal dpr = devicePixelRatioF();
            int want = (int)(qMax(view->width(), view->height()) * dpr);
            job.maxDim = (size_t)qBound(512, ((want + 255) / 256) * 256, 2304);
        }
        engine.post(job);
    }

    void onLoaded(SourcePtr loadedSource, const QString &error)
    {
        busy(false);
        if (!loadedSource) { complain(tr("could not open: %1").arg(error)); return; }
        source = loadedSource;
        closeSheet();
        view->clear();
        view->setHint(tr("rendering ..."));
        for (int k = 0; k < 3; ++k) { ++engine.fullToken[k]; fullPending[k] = false; }
        pinnedRecipe.clear();
        pinnedParams.clear();
        shownAct[Pinned]->setEnabled(false);
        againstAct[Pinned]->setEnabled(false);
        takeAct->setEnabled(false);
        setShown(Current);
        const QFileInfo info(source->path);
        setWindowTitle(QStringLiteral("%1 — polajuice").arg(info.fileName()));
        QSettings().setValue(QStringLiteral("dir"), info.absolutePath());
        exportAct->setEnabled(true);
        const bool raw = source->raw;
        rows["highlights"]->setEnabled(raw);
        rows["recover"]->setEnabled(raw);
        say(tr("%1: %2 × %3%4").arg(info.fileName()).arg(source->width).arg(source->height).arg(raw ? tr(", raw (scene-linear)") : QString()));
        render();
    }

    void onRendered(const Rendered &r)
    {
        if (r.generation != generation) return;       /* a newer look is on its way */
        if (!r.error.isEmpty()) { complain(r.error); return; }
        if (r.recipe != lastRecipe) dropFull(Current);       /* the loupe's full-size picture is of another look */
        view->setLayer(Current, r.image, r.geo);
        if (!r.original.isNull()) view->setLayer(Original, r.original, r.originalGeo);
        renderedParams = r.params;
        if (view->loupeOn()) loupeTimer.start();
        histogram->setImage(r.image);
        clipping->setText(histogram->summary());
        graph->setCurve(r);
        lastRecipe = r.recipe;
        timing->setText(tr("%1 × %2 in %3 s").arg(r.image.width()).arg(r.image.height()).arg(r.ms / 1000.0, 0, 'f', 2));
        if (complaining) { complaining = false; statusBar()->clearMessage(); }
        if (!rendered) { rendered = true; emit firstRender(); }
        emit renderDone();
        if (!shotPath.isEmpty() && !shotArmed) {
            shotArmed = true;
            auto snap = [this]() { const QString path = shotPath; QTimer::singleShot(200, this, [this, path]() { grab().save(path); QCoreApplication::exit(0); }); };
            if (demo == QLatin1String("wipe")) { wipeAct->setChecked(true); view->setWipe(true); snap(); }
            else if (demo == QLatin1String("loupe")) {
                loupeAct->setChecked(true);
                view->setLoupe(true);
                view->setPointer(QPointF(view->width() * 0.45, view->height() * 0.4));
                connect(this, &MainWindow::fullDone, this, snap);
                requestFull(Current);
            } else if (demo.startsWith(QLatin1String("bracket:"))) {
                connect(this, &MainWindow::sheetDone, this, snap);
                runBracket(demo.mid(8).toLatin1());
            } else snap();
        }
    }

    /* ---- A, the loupe's full-size pictures ---- */
    void setShown(Kind k)
    {
        if (k == Pinned && !view->has(Pinned)) k = Current;
        view->setShown(k);
        shownAct[k]->setChecked(true);
        if (view->loupeOn() && source) requestFull(view->shownKind());
    }

    void pin()
    {
        if (!view->has(Current)) return;
        view->pin();
        fullPending[Pinned] = false;
        ++engine.fullToken[Pinned];
        pinnedParams = renderedParams;
        pinnedRecipe = lastRecipe;
        shownAct[Pinned]->setEnabled(true);
        againstAct[Pinned]->setEnabled(true);
        takeAct->setEnabled(true);
        againstAct[Pinned]->setChecked(true);
        view->setWipeAgainst(Pinned);
        say(tr("pinned as A — change the look, then A shows it again and W wipes between the two"));
    }

    void dropFull(Kind k)
    {
        ++engine.fullToken[k];
        fullPending[k] = false;
        view->setFull(k, QImage());
    }

    /* the loupe needs the picture at full size: made once per look, off
     * the window's thread, and only when something asks */
    void requestFull(Kind k)
    {
        if (!source || view->hasFull(k) || fullPending[k]) return;
        if (k == Pinned && pinnedParams.isEmpty()) return;
        if (k == Current && renderedParams.isEmpty()) return;
        fullPending[k] = true;
        Job job;
        job.kind = Job::Full;
        job.source = source;
        job.tag = k;
        job.token = ++engine.fullToken[k];
        job.params = k == Pinned ? pinnedParams : renderedParams;
        engine.post(job);
    }

    void onFull(int tag, quint64 token, const QImage &image, const QString &error)
    {
        if (token != engine.fullToken[tag]) return;      /* the look moved on */
        fullPending[tag] = false;
        if (!error.isEmpty()) { complain(error); return; }
        view->setFull((Kind)tag, image);
        emit fullDone(tag);
    }

    /* ---- brackets and contact sheets ---- */
    static Params with(Params p, const QByteArray &key, const QByteArray &value)
    {
        for (Pair &pair : p) if (pair.first == key) pair.second = value;
        return p;
    }

public:
    /* the cells a bracket over 'key' would have, around the controls as they are */
    QVector<SheetView::Cell> bracketCells(const QByteArray &key) const
    {
        QVector<SheetView::Cell> cells;
        auto number = [&cells](double v, double cur, bool sign) {
            SheetView::Cell c;
            c.value = QByteArray::number(v, 'g', 6);
            c.caption = (sign && v > 0 ? QStringLiteral("+") : QString()) + QString::number(v, 'g', 6);
            c.current = std::fabs(v - cur) < 1e-6;
            cells << c;
        };
        auto around = [&](double cur, double span, double step, double lo, double hi) {
            for (double d = -span; d <= span + 1e-9; d += step) {
                double v = std::round((cur + d) * 1000.0) / 1000.0;
                if (v >= lo - 1e-9 && v <= hi + 1e-9) number(v, cur, true);
            }
        };
        auto fixed = [&](std::initializer_list<double> list, double cur) { for (double v : list) number(v, cur, false); };
        auto named = [&cells](const QByteArray &value, const QString &caption, bool current) {
            SheetView::Cell c;
            c.value = value; c.caption = caption; c.current = current;
            cells << c;
        };
        const double cur = rows.contains(key) ? rows[key]->value() : 0.0;
        if (key == "ev") around(cur, 1.0, 0.25, -4, 4);
        else if (key == "temp" || key == "shadows") around(cur, 1.0, 0.25, -2, 2);
        else if (key == "rotate") around(cur, 2.0, 0.5, -15, 15);
        else if (key == "strength") fixed({0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9, 1}, cur);
        else if (key == "age") fixed({0, 0.125, 0.25, 0.375, 0.5, 0.625, 0.75, 0.875, 1}, cur);
        else if (key == "halation" || key == "edge" || key == "sharpen") fixed({0, 0.25, 0.5, 0.75, 1, 1.25, 1.5, 1.75, 2}, cur);
        else if (key == "contrast") fixed({-1, -0.75, -0.5, -0.25, 0, 0.25, 0.5, 0.75, 1}, cur);
        else if (key == "grad") fixed({0, 0.25, 0.5, 0.75, 1, 1.5, 2, 2.5, 3}, cur);
        else if (key == "distortion") fixed({-0.12, -0.09, -0.06, -0.03, 0, 0.03, 0.06, 0.09, 0.12}, cur);
        else if (key == "radial") fixed({-1.5, -1, -0.5, -0.25, 0, 0.25, 0.5, 1, 1.5}, cur);
        else if (key == "keystonev") fixed({-0.6, -0.4, -0.2, -0.1, 0, 0.1, 0.2, 0.4, 0.6}, cur);
        else if (key == "grainamount") fixed({0, 0.3, 0.5, 0.7, 1, 1.5, 2, 3, 4}, cur);
        else if (key == "grainsize") fixed({0.5, 0.7, 1, 1.3, 1.6, 2, 2.5, 3, 4}, cur);
        else if (key == "develop") {
            static const char *modes[] = {"pull-2", "pull-1", "normal", "push+1", "push+2", "push+3", "push+4", "cross", "cross+1"};
            for (const char *m : modes) named(m, QString::fromLatin1(m), develop->currentText().trimmed() == QLatin1String(m));
        } else if (key == "aperture") {
            /* the chosen lens, stop by stop */
            for (int i = 0; lensIndex() > 0 && i < aperture->count(); ++i)
                named(aperture->itemData(i).toByteArray(), i ? aperture->itemText(i) : tr("wide open"), i == aperture->currentIndex());
        } else if (key == "glass") {
            for (size_t i = 0; i < pj_glass_count(); ++i) named(pj_glass_at(i)->id, QString::fromLatin1(pj_glass_at(i)->id), glass->currentData().toByteArray() == pj_glass_at(i)->id);
        } else if (key == "film") {
            /* every stock the camera takes, as its menu lists them */
            for (int i = 0; i < film->count(); ++i) {
                const QByteArray stem = film->itemData(i).toByteArray();
                if (!stem.isEmpty() && stem != "auto" && stem != "none") named(stem, QString::fromUtf8(stem), i == film->currentIndex());
            }
        }
        return cells;
    }

private:
    void runBracket(const QByteArray &key)
    {
        if (!source) { complain(tr("open a photograph first")); return; }
        const QVector<SheetView::Cell> cells = bracketCells(key);
        if (cells.isEmpty()) {
            complain(key == "film" ? tr("no film library here, or this camera takes no film") : key == "aperture" ? tr("choose a real lens first (the Lens tab)") : tr("nothing to bracket"));
            return;
        }
        sheetKey = key;
        const QString what = axis->itemText(qMax(0, axis->findData(key)));
        sheet->begin(key == "film" ? tr("contact sheet — %1 stocks for %2").arg(cells.size()).arg(QString::fromLatin1(camera->currentData().toByteArray()))
                     : key == "glass" ? tr("contact sheet — %1 real lenses").arg(cells.size())
                     : key == "aperture" ? tr("bracket — %1, stop by stop").arg(QString::fromLatin1(glass->currentData().toByteArray()))
                     : tr("bracket — %1").arg(what), cells);
        stack->setCurrentWidget(sheet);
        sheet->setFocus();
        const quint64 token = ++engine.sheetToken;
        const Params base = params();
        const int edge = (int)(qMax(view->width(), view->height()) * devicePixelRatioF() / sheet->columns());
        for (int i = 0; i < cells.size(); ++i) {
            Job job;
            job.kind = Job::Cell;
            job.source = source;
            job.params = with(base, key, cells[i].value);
            job.maxDim = (size_t)qBound(200, (edge / 50) * 50, 600);
            job.token = token;
            job.index = i;
            engine.post(job);
        }
        say(tr("bracket: rendering %1 pictures ...").arg(cells.size()));
    }

    void onCell(quint64 token, int index, const QImage &image, const QString &error)
    {
        if (token != engine.sheetToken) return;
        sheet->setCell(index, image, !error.isEmpty());
        if (sheet->finished() == sheet->count()) { say(tr("click a picture to take it; Esc closes")); emit sheetDone(); }
        else say(tr("bracket: %1 of %2").arg(sheet->finished()).arg(sheet->count()));
    }

    void takeCell(int index)
    {
        const QByteArray value = sheet->cell(index).value, key = sheetKey;
        closeSheet();
        if (key == "develop") develop->setCurrentText(QString::fromLatin1(value));
        else if (key == "aperture") setAperture(value.toDouble());
        else if (key == "glass") { loading = true; glass->setCurrentIndex(qMax(0, glass->findData(value))); loading = false; lensChanged(); }
        else if (key == "film") { loading = true; film->setCurrentIndex(qMax(0, film->findData(value))); loading = false; }
        else if (rows.contains(key)) rows[key]->set(value.toDouble());
        changed();
        say(tr("took %1 = %2").arg(QString::fromLatin1(key), sheet->cell(index).caption));
    }

    void closeSheet()
    {
        ++engine.sheetToken;                 /* cells still waiting are dropped */
        if (stack->currentWidget() == sheet) { stack->setCurrentWidget(view); view->setFocus(); }
    }

    /* ---- looks kept by name ---- */
public:
    QString looksDir() const
    {
        if (!looksOverride.isEmpty()) return looksOverride;
        const QString base = source ? QFileInfo(source->path).absolutePath() : !folder.isEmpty() ? folder : lastDir();
        return QDir(base).filePath(QStringLiteral("looks"));
    }
    /* one path component, nothing hidden: the server's rule, so a look
     * kept here is one the page lists */
    static bool lookNameOk(const QString &name)
    {
        if (name.isEmpty() || name.size() > 120 || name.startsWith(QLatin1Char('.'))) return false;
        for (const QChar c : name) if (c == QLatin1Char('/') || c == QLatin1Char('\\') || c.unicode() < 32) return false;
        return true;
    }
    QStringList keptLooks() const
    {
        QStringList names;
        for (const QString &file : QDir(looksDir()).entryList({QStringLiteral("*.recipe")}, QDir::Files, QDir::Name | QDir::IgnoreCase))
            names << file.left(file.size() - 7);
        return names;
    }
    QString keepLook(const QString &name)
    {
        if (!lookNameOk(name)) return tr("a look's name cannot be empty, start with a dot, or contain a slash");
        if (!QDir().mkpath(looksDir())) return tr("cannot make %1").arg(QDir::toNativeSeparators(looksDir()));
        QFile f(QDir(looksDir()).filePath(name + QStringLiteral(".recipe")));
        /* the engine's own text when the picture on view is this look:
         * it names the film the camera chose */
        const bool settled = !lastRecipe.isEmpty() && renderedParams == params();
        if (!f.open(QIODevice::WriteOnly) || f.write((settled ? lastRecipe : stateText()).toUtf8()) < 0) return tr("cannot write %1").arg(f.fileName());
        return QString();
    }
    bool applyLook(const QString &name)
    {
        QFile f(QDir(looksDir()).filePath(name + QStringLiteral(".recipe")));
        if (!f.open(QIODevice::ReadOnly)) { complain(tr("the look '%1' is gone").arg(name)); return false; }
        const QString note = applyRecipe(QString::fromUtf8(f.readAll()));
        undoCommit();
        if (note.isEmpty()) say(tr("look '%1'").arg(name)); else complain(tr("look '%1' — %2").arg(name, note));
        return true;
    }

private:
    void keepLookDialog()
    {
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Keep this look"), tr("A name for the look (it is kept as looks/NAME.recipe beside the pictures):"), QLineEdit::Normal, QString(), &ok).trimmed();
        if (!ok || name.isEmpty()) return;
        const QString error = keepLook(name);
        if (error.isEmpty()) say(tr("kept %1").arg(QDir::toNativeSeparators(QDir(looksDir()).filePath(name + QStringLiteral(".recipe")))));
        else complain(error);
    }

    /* ---- camera, film, lens ---- */
    void cameraChanged()
    {
        const QByteArray cam = camera->currentData().toByteArray();
        char traits[512], processes[256];
        pj_preset_film_processes(cam.constData(), processes, sizeof processes);
        const char *format = pj_preset_format(cam.constData());
        cameraNote->setText(QString::fromUtf8(pj_preset_description(cam.constData())) + QStringLiteral(". ") +
                            QString::fromUtf8(pj_preset_traits(cam.constData(), traits, sizeof traits)) +
                            (format ? tr(". Frame: %1").arg(QString::fromUtf8(format)) : QString()));
        const bool was = loading;
        loading = true;
        const QByteArray before = film->currentData().toByteArray();
        film->clear();
        const char *canonical = pj_preset_default_film(cam.constData());
        if (!processes[0]) film->addItem(tr("sealed process: no film"), QByteArray("none"));
        else {
            film->addItem(canonical ? tr("the camera's film (%1)").arg(QString::fromUtf8(canonical)) : tr("the camera's own color"), QByteArray("auto"));
            film->addItem(tr("no film: built-in color"), QByteArray("none"));
            /* the library, a family a folder, the stocks this camera takes */
            QDir root(QString::fromUtf8(film_library_root()));
            const QStringList families = root.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
            for (const QString &family : families) {
                QDir dir(root.filePath(family));
                const QStringList cubes = dir.entryList({QStringLiteral("*.cube")}, QDir::Files, QDir::Name);
                if (cubes.isEmpty()) continue;
                const char *process = film_process_of(QFile::encodeName(dir.filePath(cubes.first())).constData());
                if (process && !pj_preset_accepts_film(cam.constData(), process)) continue;
                film->insertSeparator(film->count());
                for (const QString &cube : cubes) {
                    const QString stem = QFileInfo(cube).completeBaseName();
                    film->addItem(stem, stem.toUtf8());
                }
            }
        }
        int again = film->findData(before);
        film->setCurrentIndex(again >= 0 ? again : 0);
        if (print->count() == 0) {
            print->addItem(tr("none"), QByteArray("none"));
            QDir prints(QString::fromUtf8(print_library_root()));
            const QStringList cubes = prints.entryList({QStringLiteral("*.cube")}, QDir::Files, QDir::Name);
            for (const QString &cube : cubes) print->addItem(QFileInfo(cube).completeBaseName(), QFileInfo(cube).completeBaseName().toUtf8());
        }
        const bool instant = pj_preset_is_instant(cam.constData());
        develop->setEnabled(!instant);
        rows["edge"]->setEnabled(!instant);
        crop->setEnabled(format != nullptr);
        loading = was;
    }

    int lensIndex() const { return pj_glass_find(glass->currentData().toByteArray().constData()); }

    void lensChanged()
    {
        const bool was = loading;
        loading = true;
        const double before = aperture->currentData().toDouble();
        aperture->clear();
        const int index = lensIndex();
        if (index > 0) {
            float stops[12];
            size_t n = pj_glass_stops(index, stops, 12);
            aperture->addItem(tr("wide open (f/%1)").arg(stops[0]), QByteArray("0"));
            for (size_t i = 1; i < n; ++i) aperture->addItem(QStringLiteral("f/%1").arg(stops[i]), QByteArray::number(stops[i]));
        } else aperture->addItem(tr("wide open"), QByteArray("0"));
        aperture->setEnabled(index > 0 && aperture->count() > 1);
        loading = was;
        setAperture(aperture->findData(QByteArray::number(before)) >= 0 ? before : 0.0);
        syncLens();
    }

    void setAperture(double f)
    {
        const bool was = loading;
        loading = true;
        int i = aperture->findData(QByteArray::number(f));
        if (i < 0 && f > 0.0) { aperture->addItem(QStringLiteral("f/%1").arg(f), QByteArray::number(f)); i = aperture->count() - 1; }
        aperture->setCurrentIndex(i < 0 ? 0 : i);
        loading = was;
    }

    /* what the chosen lens does at the chosen stop, in a sentence */
    void syncLens()
    {
        const int index = lensIndex();
        if (index <= 0) {
            lensNote->setText(tr("%1 real lenses, from measured data where there is any. The letter after a name says how much: A measured, B in part, C from descriptions.").arg(pj_glass_count()));
            return;
        }
        const PjGlassInfo *g = pj_glass_at((size_t)index - 1);
        PjGlassState st;
        pj_glass_state(index, (float)aperture->currentData().toDouble(), &st);
        QStringList parts;
        parts << tr("corners %1 stops down").arg(st.falloff, 0, 'f', 1) << tr("%1/%2 lines/mm center/edge").arg(qRound(st.res_center)).arg(qRound(st.res_edge));
        if (st.glow >= 0.02f) parts << tr("glow %1%").arg(qRound(st.glow * 100.0f));
        if (st.swirl >= 1.5f) parts << tr("swirl");
        if (std::fabs(st.distortion) >= 0.005f) parts << tr("%1% %2").arg(std::fabs(st.distortion) * 100.0, 0, 'f', 1).arg(st.distortion > 0 ? tr("barrel") : tr("pincushion"));
        QString design = QString::fromUtf8(g->design), note = QString::fromUtf8(g->note);
        design[0] = design[0].toUpper();
        note[0] = note[0].toUpper();
        lensNote->setText(tr("%1; %2. At f/%3: %4. %5. (%6: %7)").arg(design, QString::fromUtf8(g->coating)).arg(st.fnumber).arg(parts.join(QStringLiteral(", ")), note)
                              .arg(QLatin1Char(g->grade)).arg(g->grade == 'A' ? tr("measured") : g->grade == 'B' ? tr("measured in part") : tr("from descriptions, not measured")));
    }

    /* ---- undo: a settled state of the controls is a step ---- */
    void undoCommit()
    {
        undoTimer.stop();
        const QString now = stateText();
        if (undoIndex >= 0 && undoStack[undoIndex] == now) return;
        undoStack = undoStack.mid(0, undoIndex + 1);
        undoStack << now;
        if (undoStack.size() > 200) undoStack.removeFirst();
        undoIndex = (int)undoStack.size() - 1;
        refreshUndo();
    }
    void undoGo(int by)
    {
        if (undoTimer.isActive()) undoCommit();          /* what has not settled is a step too */
        const int to = undoIndex + by;
        if (to < 0 || to >= undoStack.size()) return;
        const QString what = describe(undoStack[undoIndex], undoStack[to]);
        undoIndex = to;
        undoing = true;
        applyRecipe(undoStack[to]);
        undoing = false;
        undoTimer.stop();
        refreshUndo();
        say(by < 0 ? tr("undid %1").arg(what) : tr("redid %1").arg(what));
    }
    static QString describe(const QString &from, const QString &to)
    {
        QMap<QString, QString> a, b;
        for (const QString &l : from.split(QLatin1Char('\n'))) { int e = l.indexOf(QLatin1Char('=')); if (e > 0) a.insert(l.left(e), l.mid(e + 1)); }
        for (const QString &l : to.split(QLatin1Char('\n'))) { int e = l.indexOf(QLatin1Char('=')); if (e > 0) b.insert(l.left(e), l.mid(e + 1)); }
        QStringList parts;
        for (auto it = a.constBegin(); it != a.constEnd(); ++it)
            if (b.value(it.key()) != it.value()) parts << QStringLiteral("%1 %2 to %3").arg(it.key(), it.value(), b.value(it.key()));
        if (parts.size() > 3) return tr("%1 changes").arg(parts.size());
        return parts.join(QStringLiteral(", "));
    }
    void refreshUndo()
    {
        undoAct->setEnabled(undoIndex > 0);
        redoAct->setEnabled(undoIndex >= 0 && undoIndex + 1 < undoStack.size());
        undoAct->setToolTip(undoIndex > 0 ? tr("Undo: %1").arg(describe(undoStack[undoIndex], undoStack[undoIndex - 1])) : tr("Nothing to undo"));
        redoAct->setToolTip(redoAct->isEnabled() ? tr("Redo: %1").arg(describe(undoStack[undoIndex], undoStack[undoIndex + 1])) : tr("Nothing to redo"));
    }

    /* ---- files ---- */
    QString lastDir() const
    {
        if (source) return QFileInfo(source->path).absolutePath();
        return QSettings().value(QStringLiteral("dir"), QStandardPaths::writableLocation(QStandardPaths::PicturesLocation)).toString();
    }

    void openFolder(const QString &dir)
    {
        folder = dir;
        strip->clear();
        pendingThumbs.clear();
        QDir d(dir);
        const QStringList names = d.entryList(QDir::Files, QDir::Name | QDir::IgnoreCase);
        QString first;
        for (const QString &name : names) {
            if (!isImageName(name) || isExportName(name)) continue;
            QListWidgetItem *item = new QListWidgetItem(name);
            item->setData(Qt::UserRole, d.filePath(name));
            item->setToolTip(name);
            item->setSizeHint(QSize(112, 92));
            strip->addItem(item);
            pendingThumbs << item;
            if (first.isEmpty()) first = d.filePath(name);
        }
        strip->setVisible(strip->count() > 0);
        thumbTimer.start();
        if (first.isEmpty()) complain(tr("no photographs in %1").arg(QDir::toNativeSeparators(dir)));
        else { QSettings().setValue(QStringLiteral("dir"), dir); if (!source) open(first); }
    }

    /* thumbnails one at a time between events; a raw file gets its name only */
    void nextThumb()
    {
        if (pendingThumbs.isEmpty()) { thumbTimer.stop(); return; }
        QListWidgetItem *item = pendingThumbs.takeFirst();
        QImageReader reader(item->data(Qt::UserRole).toString());
        reader.setAutoTransform(true);
        QSize size = reader.size();
        if (!size.isValid()) return;
        size.scale(192, 128, Qt::KeepAspectRatio);
        reader.setScaledSize(size);
        QImage thumb = reader.read();
        if (!thumb.isNull()) item->setIcon(QIcon(QPixmap::fromImage(thumb)));
    }

    QString defaultExportName() const
    {
        const QFileInfo info(source->path);
        return info.dir().filePath(info.completeBaseName() + QLatin1Char('_') + QString::fromLatin1(camera->currentData().toByteArray()) + QStringLiteral(".jpg"));
    }

    void exportTo(const QString &out)
    {
        Job job;
        job.kind = Job::Export;
        job.source = source;
        job.params = params();
        job.out = out;
        job.quality = quality;
        busy(true);
        say(tr("rendering at full size ..."));
        engine.post(job);
    }

    void exportAs()
    {
        if (!source) return;
        QString out = QFileDialog::getSaveFileName(this, tr("Export"), defaultExportName(), tr("JPEG (*.jpg *.jpeg);;PNG (*.png)"));
        if (out.isEmpty()) return;
        if (QFileInfo(out).suffix().isEmpty()) out += QStringLiteral(".jpg");
        exportTo(out);
    }

    void batch()
    {
        const QString dir = QFileDialog::getExistingDirectory(this, tr("Apply this look to every photograph in a folder"), folder.isEmpty() ? lastDir() : folder);
        if (dir.isEmpty()) return;
        QDir d(dir);
        QStringList files;
        for (const QString &name : d.entryList(QDir::Files, QDir::Name | QDir::IgnoreCase))
            if (isImageName(name) && !isExportName(name)) files << d.filePath(name);
        if (files.isEmpty()) { complain(tr("no photographs in %1").arg(QDir::toNativeSeparators(dir))); return; }
        const QString cam = QString::fromLatin1(camera->currentData().toByteArray());
        if (QMessageBox::question(this, tr("Apply to folder"),
                tr("Render %1 photographs with this look?\n\nEach is written beside its source as NAME_%2.jpg; the sources are not touched.").arg(files.size()).arg(cam))
            != QMessageBox::Yes) return;
        batchFiles(files);
    }

    void batchFiles(const QStringList &files)
    {
        progress = new QProgressDialog(tr("starting ..."), tr("Stop"), 0, (int)files.size(), this);
        progress->setWindowModality(Qt::WindowModal);
        progress->setMinimumDuration(0);
        connect(progress, &QProgressDialog::canceled, this, [this]() { engine.cancel = true; });
        engine.cancel = false;
        Job job;
        job.kind = Job::Batch;
        job.params = params();
        job.files = files;
        job.quality = quality;
        engine.post(job);
    }

    void onBatchDone(int written, int failed, const QString &errors)
    {
        if (progress) { progress->reset(); progress->deleteLater(); progress = nullptr; }
        engine.cancel = false;
        if (failed && failFast) fprintf(stderr, "polajuice-qt: %s\n", errors.toUtf8().constData());
        else if (failed) QMessageBox::warning(this, tr("Apply to folder"), tr("%1 written, %2 failed:\n\n%3").arg(written).arg(failed).arg(errors));
        else say(tr("%1 photographs written").arg(written));
        emit batchFinished(written, failed);
    }

    void loadRecipe()
    {
        const QString path = QFileDialog::getOpenFileName(this, tr("Load a recipe"), lastDir(), tr("Recipes and polajuice JPEGs (*.recipe *.txt *.jpg *.jpeg);;All files (*)"));
        if (path.isEmpty()) return;
        loadRecipeFile(path);
    }

public:
    bool loadRecipeFile(const QString &path)
    {
        QString text;
        if (path.endsWith(QStringLiteral(".jpg"), Qt::CaseInsensitive) || path.endsWith(QStringLiteral(".jpeg"), Qt::CaseInsensitive)) {
            char *comment = pj_jpeg_read_comment(QFile::encodeName(path).constData());
            if (comment) { text = QString::fromUtf8(comment); free(comment); }
        } else {
            QFile f(path);
            if (f.open(QIODevice::ReadOnly)) text = QString::fromUtf8(f.readAll());
        }
        if (!text.contains(QLatin1Char('='))) { complain(tr("%1 holds no recipe").arg(QFileInfo(path).fileName())); return false; }
        const QString note = applyRecipe(text);
        undoCommit();
        if (note.isEmpty()) say(tr("recipe loaded from %1").arg(QFileInfo(path).fileName()));
        else complain(tr("recipe loaded from %1 — %2").arg(QFileInfo(path).fileName(), note));
        return true;
    }

private:
    void saveRecipe()
    {
        QString path = QFileDialog::getSaveFileName(this, tr("Save the recipe"), QDir(lastDir()).filePath(QStringLiteral("look.recipe")), tr("Recipes (*.recipe)"));
        if (path.isEmpty()) return;
        if (QFileInfo(path).suffix().isEmpty()) path += QStringLiteral(".recipe");
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly) || f.write((lastRecipe.isEmpty() ? stateText() : lastRecipe).toUtf8()) < 0) { complain(tr("could not write %1").arg(path)); return; }
        say(tr("wrote %1 (polajuice apply PHOTO --recipe %2)").arg(QDir::toNativeSeparators(path), QFileInfo(path).fileName()));
    }

    /* the command that makes this picture */
    QString commandLine() const
    {
        auto quote = [](const QString &s) {
            static const QRegularExpression plain(QStringLiteral("^[A-Za-z0-9_.+\\-/]+$"));
            return plain.match(s).hasMatch() ? s : QLatin1Char('\'') + QString(s).replace(QLatin1Char('\''), QStringLiteral("'\\''")) + QLatin1Char('\'');
        };
        QStringList parts = {QStringLiteral("polajuice"), QStringLiteral("apply"), quote(source ? QFileInfo(source->path).fileName() : QStringLiteral("PHOTO"))};
        const Params list = params();
        size_t count = 0;
        const PjSceneKey *keys = pj_scene_keys(&count);
        for (const Pair &p : list) {
            const QString v = QString::fromUtf8(p.second);
            if (p.first == "camera") parts << QStringLiteral("-c") << quote(v);
            else if (p.first == "film") { if (v == QLatin1String("none")) parts << QStringLiteral("--no-film"); else if (v != QLatin1String("auto")) parts << QStringLiteral("-f") << quote(v); }
            else if (p.first == "print" || p.first == "filter" || p.first == "glass") { if (v != QLatin1String("none")) parts << QStringLiteral("--") + QString::fromLatin1(p.first) << quote(v); }
            else if (p.first == "develop") { if (v != QLatin1String("normal")) parts << QStringLiteral("--develop") << v; }
            else if (p.first == "grain") { if (v != QLatin1String("classic")) parts << QStringLiteral("--grain") << v; }
            else if (p.first == "crop") { if (v == QLatin1String("full")) parts << QStringLiteral("--crop") << v; }
            else if (p.first == "seed") parts << QStringLiteral("--seed") << v;
            else {
                double rest = p.first == "strength" || p.first == "halation" ? 1.0 : 0.0;
                for (size_t i = 0; i < count; ++i) if (p.first == keys[i].key) rest = keys[i].neutral;
                if (v.toDouble() != rest) parts << QStringLiteral("--") + QString::fromLatin1(p.first) << v;
            }
        }
        return parts.join(QLatin1Char(' '));
    }

    void say(const QString &text) { complaining = false; statusBar()->setStyleSheet(QString()); statusBar()->showMessage(text); }
    void complain(const QString &text)
    {
        complaining = true;
        statusBar()->setStyleSheet(QStringLiteral("color: #b3261e;"));
        statusBar()->showMessage(text);
        if (failFast) { fprintf(stderr, "polajuice-qt: %s\n", text.toUtf8().constData()); QTimer::singleShot(0, []() { QCoreApplication::exit(1); }); }
    }
    void busy(bool on) { if (on) QApplication::setOverrideCursor(Qt::BusyCursor); else QApplication::restoreOverrideCursor(); }

    Engine engine;
    SourcePtr source;
    quint64 generation = 0;
    bool loading = false, undoing = false, rendered = false, complaining = false, failFast = false;
    int quality = 92;
    QString lastRecipe, folder, shotPath, demo, pinnedRecipe, looksOverride;
    Params renderedParams, pinnedParams;
    bool fullPending[3] = {false, false, false}, shotArmed = false;
    QByteArray sheetKey;
    QTimer renderTimer, undoTimer, thumbTimer, loupeTimer;
    QStringList undoStack;
    int undoIndex = -1;
    std::vector<Spec> extra;

    ImageView *view = nullptr;
    SheetView *sheet = nullptr;
    QStackedWidget *stack = nullptr;
    QComboBox *axis = nullptr;
    Histogram *histogram = nullptr;
    ToneGraph *graph = nullptr;
    QListWidget *strip = nullptr;
    QList<QListWidgetItem *> pendingThumbs;
    QTabWidget *tabs = nullptr;
    QLabel *clipping = nullptr, *cameraNote = nullptr, *lensNote = nullptr, *timing = nullptr;
    QComboBox *camera = nullptr, *film = nullptr, *print = nullptr, *filter = nullptr, *develop = nullptr,
              *grain = nullptr, *crop = nullptr, *glass = nullptr, *aperture = nullptr;
    QLineEdit *seed = nullptr;
    QMap<QByteArray, ParamRow *> rows;
    QAction *undoAct = nullptr, *redoAct = nullptr, *exportAct = nullptr, *batchAct = nullptr, *actualAct = nullptr,
            *shownAct[3] = {nullptr, nullptr, nullptr}, *againstAct[3] = {nullptr, nullptr, nullptr},
            *pinAct = nullptr, *takeAct = nullptr, *wipeAct = nullptr, *loupeAct = nullptr, *bracketAct = nullptr;
    QProgressDialog *progress = nullptr;
};

/* ---- for the tests ------------------------------------------------------ */

/* render the look as the window exports it, then quit: 0 or 1 */
void MainWindow::renderTo(const QString &out)
{
    failFast = true;
    connect(this, &MainWindow::exportFinished, this, [](bool ok) { QCoreApplication::exit(ok ? 0 : 1); });
    connect(this, &MainWindow::firstRender, this, [this, out]() { exportTo(out); });
}

/* The paths the mouse would take, walked without one, each step waiting
 * for the render before it: pin A and change the look; A and the wipe;
 * the loupe's full-size picture; a bracket, and a cell taken from it; a
 * look kept and brought back; actual size; then the folder. */
void MainWindow::exercise()
{
    failFast = true;
    auto fail = [](const char *what) { fprintf(stderr, "polajuice-qt: exercise: %s\n", what); QCoreApplication::exit(1); };
    connect(this, &MainWindow::batchFinished, this, [](int written, int failed) { QCoreApplication::exit(written > 0 && failed == 0 ? 0 : 1); });
    connect(this, &MainWindow::renderDone, this, [this, fail]() {
        if (phase == 0) {
            phase = 1;
            pin();
            if (!view->has(Pinned) || !shownAct[Pinned]->isEnabled() || pinnedRecipe.isEmpty()) return fail("pin as A");
            rows["ev"]->set(1.0);
            changed();
        } else if (phase == 1) {
            phase = 2;
            if (!lastRecipe.contains(QStringLiteral("\nev=1\n")) || pinnedRecipe.contains(QStringLiteral("\nev=1\n"))) return fail("A kept the look it was pinned with");
            setShown(Pinned);
            if (view->shownKind() != Pinned || !shownAct[Pinned]->isChecked()) return fail("show A");
            view->grab();
            setShown(Current);
            wipeAct->setChecked(true);
            view->setWipe(true);
            if (view->leftKind() != Pinned) return fail("after a pin the wipe is against A");
            view->setWipeAt(0.3);
            const Placement pl = view->placement();
            if (!pl.wiping || pl.left.width() <= 0 || std::fabs(view->dividerAt(pl) - (pl.frameLeft + 0.3 * (pl.frameRight - pl.frameLeft))) > 1e-6) return fail("the wipe's divider");
            view->grab();
            view->setWipeAgainst(Original);
            if (view->leftKind() != Original || !view->placement().wiping) return fail("wipe against the original");
            view->grab();
            wipeAct->setChecked(false);
            view->setWipe(false);
            loupeAct->setChecked(true);
            view->setLoupe(true);
            view->setPointer(QPointF(view->width() / 2.0, view->height() / 2.0));
            requestFull(Current);
        } else if (phase == 4) {
            phase = 5;
            if (rows["ev"]->value() != 0.0 || stack->currentWidget() != view) return fail("a bracket cell taken");
            /* a look kept by name, changed, and brought back */
            if (!keepLook(QStringLiteral("exercise look")).isEmpty() || !keptLooks().contains(QStringLiteral("exercise look"))) return fail("keep a look");
            rows["contrast"]->set(0.4);
            if (!applyLook(QStringLiteral("exercise look")) || rows["contrast"]->value() != 0.0) return fail("a kept look brought back");
            actualAct->setChecked(true);
            view->setActualSize(true);
            render();
        } else if (phase == 5) {
            phase = 6;
            if (view->imageSize().width() < (int)source->width / 2) return fail("actual size is not the full render");
            view->holdOriginal(true);
            view->grab();
            view->holdOriginal(false);
            QStringList files;
            for (int i = 0; i < strip->count(); ++i) files << strip->item(i)->data(Qt::UserRole).toString();
            if (files.isEmpty()) files << source->path;
            batchFiles(files);
        }
    });
    connect(this, &MainWindow::fullDone, this, [this, fail](int kind) {
        if (phase != 2 || kind != Current) return;
        phase = 3;
        /* the loupe's picture is the full render: the size the export would be */
        if (view->fullSize(Current).width() < view->imageSize().width() || view->fullSize(Current).width() > (int)source->width + 400) return fail("the loupe's full-size picture");
        view->grab();
        loupeAct->setChecked(false);
        view->setLoupe(false);
        runBracket("ev");
        if (stack->currentWidget() != sheet || sheet->count() != 9) return fail("a bracket of nine");
    });
    connect(this, &MainWindow::sheetDone, this, [this, fail]() {
        if (phase != 3) return;
        phase = 4;
        for (int i = 0; i < sheet->count(); ++i) if (sheet->cell(i).pm.isNull() || sheet->cell(i).failed) return fail("a bracket cell did not render");
        if (!sheet->cell(4).current || sheet->cell(0).value != "0") return fail("the bracket's cells");
        sheet->grab();
        takeCell(0);
    });
}

#define CHECK(cond, what) do { if (!(cond)) { fprintf(stderr, "polajuice-qt selftest: %s\n", what); return false; } } while (0)

bool MainWindow::selftest()
{
    /* every scene key of the engine has a control, with the engine's range */
    size_t count = 0;
    const PjSceneKey *keys = pj_scene_keys(&count);
    for (size_t i = 0; i < count; ++i) {
        const QByteArray key(keys[i].key);
        if (key == "glass" || key == "aperture") continue;
        CHECK(rows.contains(key), keys[i].key);
        CHECK(std::fabs(rows[key]->rest - keys[i].neutral) < 1e-6, "a control rests where the engine does not");
    }
    for (const Spec &s : SPECS)
        for (size_t i = 0; i < count; ++i)
            if (!strcmp(keys[i].key, s.key)) CHECK(std::fabs(s.lo - keys[i].lo) < 1e-6 && std::fabs(s.hi - keys[i].hi) < 1e-6, s.key);
    CHECK(extra.empty(), "the engine has a key this window has no name for");
    CHECK((size_t)camera->count() == pj_preset_count(), "camera menu");

    /* at rest the state is a recipe the engine reads, and the command is bare */
    const QString rest = stateText();
    CHECK(rest.contains(QStringLiteral("\nglass=none\naperture=0\n")) && rest.contains(QStringLiteral("\ngrainamount=1\n")), "state at rest");
    Look look;
    QString error;
    CHECK(Engine::build(&look, params(), &error), "the state at rest is not a look");
    look_release(&look);
    CHECK(commandLine() == QStringLiteral("polajuice apply PHOTO -c %1 --seed 42").arg(QString::fromLatin1(camera->currentData().toByteArray())), "command at rest");

    /* a slider: the spin box follows, the recipe and the command say it */
    rows["ev"]->set(0.7);
    changed();
    CHECK(stateText().contains(QStringLiteral("\nev=0.7\n")) && commandLine().contains(QStringLiteral("--ev 0.7")), "ev into the recipe");

    /* the lens: its stops, its note, the recipe by name */
    int h = glass->findData(QByteArray("helios-44"));
    CHECK(h > 0, "helios-44 in the lens menu");
    glass->setCurrentIndex(h);
    CHECK(aperture->count() == 7 && aperture->isEnabled() && aperture->itemData(1).toByteArray() == "2.8", "the Helios's stops");
    CHECK(lensNote->text().contains(QStringLiteral("At f/2: corners 1.7 stops down, 38/20 lines/mm")) && lensNote->text().contains(QStringLiteral("swirl")), "lens note");
    aperture->setCurrentIndex(aperture->findData(QByteArray("8")));
    CHECK(stateText().contains(QStringLiteral("\nglass=helios-44\naperture=8\n")), "lens into the recipe");
    CHECK(commandLine().contains(QStringLiteral("--glass helios-44 --aperture 8")), "lens into the command");
    CHECK(lensNote->text().contains(QStringLiteral("At f/8:")), "lens note at f/8");
    glass->setCurrentIndex(glass->findData(QByteArray("kinon-50")));
    CHECK(aperture->count() == 1 && !aperture->isEnabled() && stateText().contains(QStringLiteral("\naperture=0\n")), "a projection lens has one aperture");
    CHECK((size_t)(glass->count()) >= pj_glass_count() + 1, "every lens is in the menu");

    /* undo: steps are settled states; an unsettled one counts */
    undoCommit();
    rows["shadows"]->set(0.5);
    changed();
    undoGo(-1);
    CHECK(rows["shadows"]->value() == 0.0 && glass->currentData().toByteArray() == "kinon-50", "undo of an unsettled change");
    undoGo(-1);
    CHECK(glass->currentData().toByteArray() != "kinon-50", "undo of the lens");
    undoGo(1);
    undoGo(1);
    CHECK(rows["shadows"]->value() == 0.5 && glass->currentData().toByteArray() == "kinon-50" && !redoAct->isEnabled(), "redo twice");

    /* a recipe puts everything back; an unknown lens is said and left off;
     * an old recipe leaves new keys at rest */
    QString note = applyRecipe(QStringLiteral("# polajuice recipe 1\ncamera=bw-35\nfilm=none\nfilter=orange\ndevelop=push+1.5\nev=-0.5\nglass=rokkor-50\naperture=4\ntone2=0.5\ntone2at=-1.5\n"));
    CHECK(note.isEmpty(), "a sound recipe raised a note");
    CHECK(camera->currentData().toByteArray() == "bw-35" && film->currentData().toByteArray() == "none" && filter->currentData().toByteArray() == "orange", "recipe: menus");
    CHECK(develop->currentText() == QStringLiteral("push+1.5") && rows["ev"]->value() == -0.5 && rows["shadows"]->value() == 0.0, "recipe: values, and rest for what it leaves out");
    CHECK(glass->currentData().toByteArray() == "rokkor-50" && aperture->currentData().toByteArray() == "4" && rows["tone2at"]->value() == -1.5, "recipe: lens and tone");
    CHECK(Engine::build(&look, params(), &error), "the recipe's state is not a look");
    CHECK(QString::fromUtf8(look.recipe).contains(QStringLiteral("\ndevelop=push+1.5\n")) && QString::fromUtf8(look.recipe).contains(QStringLiteral("\nglass=rokkor-50\naperture=4\n")), "the engine's recipe");
    look_release(&look);
    note = applyRecipe(QStringLiteral("camera=35mm-negative\nglass=leitz-thambar\n"));
    CHECK(note.contains(QStringLiteral("leitz-thambar")) && glass->currentData().toByteArray() == "none", "an unknown lens");
    CHECK(rows["tone2"]->value() == 0.0 && develop->currentText() == QStringLiteral("push+1.5"), "a recipe leaves alone what it does not name, but a whole one rests the sliders");

    /* the tone graph's handles write the bands */
    emit graph->bandMoved(1, 0.75, -2.5);
    CHECK(rows["tone2"]->value() == 0.75 && rows["tone2at"]->value() == -2.5, "a dragged handle");
    emit graph->bandWidth(1, 1.6);
    emit graph->bandFlattened(1);
    CHECK(rows["tone2width"]->value() == 1.6 && rows["tone2"]->value() == 0.0, "width and flatten");

    /* the wipe: two pictures lie so that the same point of the file is
     * under the same point of the screen, whatever each one's crop, print
     * border, trim, turn or size */
    {
        PjRenderOptions o;
        memset(&o, 0, sizeof o);
        o.strength = 1.0f;
        PjGeometry eg;
        CHECK(pj_render_geometry_opt("polaroid-600", 900, 600, &o, &eg), "geometry of an instant print");
        const Geo print = Geo::of(eg), file = Geo::identity(900, 600);
        CHECK(print.outW > print.cropW && print.placeX > 0 && print.cropW < 900, "an instant print is cropped and bordered");
        o.rotate = 6.0f; o.trim_x = 0.1f; o.trim_y = 0.05f; o.trim_w = 0.8f; o.trim_h = 0.9f;
        CHECK(pj_render_geometry_opt("35mm-negative", 450, 300, &o, &eg), "geometry of a straightened, trimmed frame");
        const Geo turned = Geo::of(eg);                      /* and at half the size */
        CHECK(turned.rot == 6.0 && turned.trimX > 0 && turned.origW == 450, "a trimmed frame's geometry");
        const Geo *pairs[3][2] = {{&print, &file}, {&print, &turned}, {&file, &turned}};
        for (auto &pair : pairs)
            for (int actual = 0; actual < 2; ++actual) {
                const Placement pl = placeWipe(*pair[0], *pair[1], 1000, 700, actual != 0, QPointF(0, 0));
                CHECK(pl.valid && pl.wiping && pl.frameRight > pl.frameLeft, "a wipe was not placed");
                const Geo gL = pair[1]->scaled(pair[0]->origW / pair[1]->origW);
                const QPointF probes[3] = {QPointF(pair[0]->origW / 2, pair[0]->origH / 2), QPointF(pair[0]->origW * 0.3, pair[0]->origH * 0.6), QPointF(pair[0]->origW * 0.7, pair[0]->origH * 0.4)};
                for (const QPointF &f : probes) {
                    /* the shown picture is drawn straight; the left one turned by the difference about the pivot */
                    const QPointF a = pl.shown.topLeft() + pair[0]->fromFile(f) * pl.sc;
                    QPointF b = pl.left.topLeft() + gL.fromFile(f) * pl.sc;
                    QTransform t;
                    t.translate(pl.pivot.x(), pl.pivot.y());
                    t.rotate(pl.rot);
                    t.translate(-pl.pivot.x(), -pl.pivot.y());
                    b = t.map(b);
                    Geo straight = *pair[0];
                    straight.rot = 0;                      /* on screen the shown picture is not turned back */
                    const QPointF want = pl.shown.topLeft() + straight.fromFile(QPointF(pair[0]->origW / 2, pair[0]->origH / 2) +
                                         QTransform().rotate(pair[0]->rot).map(f - QPointF(pair[0]->origW / 2, pair[0]->origH / 2))) * pl.sc;
                    CHECK(QLineF(a, want).length() < 1e-6, "a picture's own geometry");
                    CHECK(QLineF(a, b).length() < 0.75, "the wipe's two pictures do not coincide");
                }
                if (!actual) CHECK(pl.shown.width() <= 1000.0 * pair[0]->outW / qMax(1.0, pair[0]->cropW) + 1 && pl.sc > 0, "the fit is on the photographs");
            }
    }
    /* and that geometry is the engine's: a bright mark at a known point of
     * the file is found in the render where the geometry says it is -
     * through a print's crop and border, and through a turn and a trim */
    {
        PjError e = {{0}};
        PjImage *card = pj_image_new(300, 200, &e);
        CHECK(card, "a test card");
        float *px = pj_image_pixels(card);
        for (int i = 0; i < 300 * 200 * 3; ++i) px[i] = 0.02f;
        for (int y = 67; y < 73; ++y) for (int x = 197; x < 203; ++x) for (int c = 0; c < 3; ++c) px[(y * 300 + x) * 3 + c] = 0.9f;
        const QPointF mark(200.0, 70.0);
        const char *looks[2] = {"camera=polaroid-600\nfilm=none\ngrainamount=0\nhalation=0\n",
                                "camera=35mm-negative\nfilm=none\ngrainamount=0\nhalation=0\nrotate=6\ntrimx=0.1\ntrimy=0.05\ntrimw=0.8\ntrimh=0.9\n"};
        for (const char *text : looks) {
            Params list;
            for (const QByteArray &line : QByteArray(text).split('\n')) { int eq = line.indexOf('='); if (eq > 0) list << Pair(line.left(eq), line.mid(eq + 1)); }
            CHECK(Engine::build(&look, list, &error), "a look for the test card");
            PjGeometry eg;
            pj_render_geometry_opt(look.camera, 300, 200, &look.options, &eg);
            PjImage *out = look_render(&look, card, 0, &e);
            look_release(&look);
            CHECK(out, "the test card rendered");
            const QImage image = toQImage(out);
            pj_image_free(out);
            const Geo g = Geo::of(eg);
            CHECK(image.width() == (int)g.outW && image.height() == (int)g.outH, "the render is the size its geometry says");
            const QPointF want = g.fromFile(mark);
            /* the mark's center of brightness, in a window about where it should be */
            double sx = 0, sy = 0, sw = 0;
            for (int y = qMax(0, (int)want.y() - 14); y < qMin(image.height(), (int)want.y() + 14); ++y)
                for (int x = qMax(0, (int)want.x() - 14); x < qMin(image.width(), (int)want.x() + 14); ++x) {
                    const double v = qMax(0, qGray(image.pixel(x, y)) - 90);
                    sx += v * (x + 0.5); sy += v * (y + 0.5); sw += v;
                }
            CHECK(sw > 0, "the mark is not where the geometry puts it");
            CHECK(QLineF(QPointF(sx / sw, sy / sw), want).length() < 1.5, "the mark is off the place its geometry gives");
        }
        pj_image_free(card);
    }
    /* which picture is left of the divider */
    {
        ImageView v;
        QImage dot(8, 8, QImage::Format_RGB888);
        dot.fill(Qt::gray);
        v.setLayer(Current, dot, Geo());
        v.setLayer(Original, dot, Geo());
        CHECK(v.shownKind() == Current && v.leftKind() == Original, "the wipe is against the original by default");
        v.setWipeAgainst(Pinned);
        CHECK(v.leftKind() == Original, "without an A the wipe falls back to the original");
        v.pin();
        CHECK(v.has(Pinned) && v.leftKind() == Pinned, "the wipe against A");
        v.setShown(Pinned);
        CHECK(v.shownKind() == Pinned && v.leftKind() == Current, "showing A, the wipe is against the current look");
        v.holdOriginal(true);
        CHECK(v.shownKind() == Original && v.leftKind() == Pinned, "held on the original");
    }
    /* brackets: nine around the value, held to the control's range; the
     * lens's own stops; every lens; nothing without a lens */
    {
        rows["ev"]->set(0.0);
        QVector<SheetView::Cell> cells = bracketCells("ev");
        CHECK(cells.size() == 9 && cells[0].value == "-1" && cells[8].value == "1" && cells[4].current && cells[5].caption == QStringLiteral("+0.25"), "bracket of exposure");
        rows["ev"]->set(3.5);
        CHECK(bracketCells("ev").size() == 7 && bracketCells("ev").last().value == "4", "a bracket stops at the control's end");
        rows["ev"]->set(0.0);
        CHECK(bracketCells("develop").size() == 9 && bracketCells("grainsize").size() == 9 && bracketCells("rotate").size() == 9, "the fixed brackets");
        glass->setCurrentIndex(0);
        CHECK(bracketCells("aperture").isEmpty(), "an aperture bracket without a lens");
        glass->setCurrentIndex(glass->findData(QByteArray("helios-44")));
        cells = bracketCells("aperture");
        CHECK(cells.size() == 7 && cells[0].value == "0" && cells[0].caption == QStringLiteral("wide open") && cells[0].current && cells[1].value == "2.8", "bracket of the aperture");
        cells = bracketCells("glass");
        CHECK((size_t)cells.size() == pj_glass_count() && cells[1].current && cells[1].value == "helios-44", "contact sheet of lenses");
        glass->setCurrentIndex(0);
        for (int i = 0; i < axis->count(); ++i) {
            const QByteArray key = axis->itemData(i).toByteArray();
            CHECK(key == "develop" || key == "aperture" || key == "glass" || key == "film" || rows.contains(key), "a bracket axis names no control");
        }
    }
    /* looks kept by name: a file a name, listed, brought back, and a name
     * the server would refuse refused here */
    {
        QTemporaryDir tmp;
        looksOverride = tmp.filePath(QStringLiteral("looks"));
        CHECK(keptLooks().isEmpty(), "no looks to begin with");
        rows["shadows"]->set(0.75);
        CHECK(keepLook(QStringLiteral("evening, warm")).isEmpty(), "keep a look");
        CHECK(QFile::exists(tmp.filePath(QStringLiteral("looks/evening, warm.recipe"))) && keptLooks() == QStringList{QStringLiteral("evening, warm")}, "the kept look's file");
        rows["shadows"]->set(0.0);
        CHECK(applyLook(QStringLiteral("evening, warm")) && rows["shadows"]->value() == 0.75, "a kept look brought back");
        CHECK(!keepLook(QStringLiteral("../escape")).isEmpty() && !keepLook(QStringLiteral(".hidden")).isEmpty() && !keepLook(QString()).isEmpty(), "a bad look name was accepted");
        CHECK(lookNameOk(QStringLiteral("ws test")) && !lookNameOk(QStringLiteral("a\\b")), "look names");
        looksOverride.clear();
        rows["shadows"]->set(0.0);
    }

    /* an instant camera takes no development */
    camera->setCurrentIndex(camera->findData(QByteArray("polaroid-600")));
    CHECK(!develop->isEnabled(), "an instant camera's development");
    fprintf(stderr, "polajuice-qt selftest: controls, recipe, command, lens, undo, tone handles, wipe geometry, brackets and kept looks agree with the engine\n");
    return true;
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("polajuice"));
    QCoreApplication::setApplicationName(QStringLiteral("polajuice-qt"));
    QCoreApplication::setApplicationVersion(QString::fromLatin1(pj_version_string()));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("polajuice: a camera, a film and a lens for a photograph, in a window.\n"
                                                    "The look is the one 'polajuice apply' makes; File > Save recipe writes it for the command line."));
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addPositionalArgument(QStringLiteral("photo"), QStringLiteral("A photograph, or a folder of them, to open."), QStringLiteral("[PHOTO|FOLDER]"));
    QCommandLineOption recipeOpt(QStringLiteral("recipe"), QStringLiteral("Start from a recipe file, or from a JPEG polajuice rendered."), QStringLiteral("FILE"));
    QCommandLineOption setOpt(QStringLiteral("set"), QStringLiteral("Set a recipe key: --set glass=helios-44 (repeatable)."), QStringLiteral("KEY=VALUE"));
    QCommandLineOption renderOpt(QStringLiteral("render-to"), QStringLiteral("Render the look at full size to FILE and quit (for tests)."), QStringLiteral("FILE"));
    QCommandLineOption shotOpt(QStringLiteral("screenshot"), QStringLiteral("Save a picture of the window after the first render and quit (for tests)."), QStringLiteral("FILE"));
    QCommandLineOption tabOpt(QStringLiteral("tab"), QStringLiteral("The tab to show (for tests)."), QStringLiteral("N"));
    QCommandLineOption showOpt(QStringLiteral("show"), QStringLiteral("What the screenshot shows: wipe, loupe or bracket:KEY (for tests)."), QStringLiteral("WHAT"));
    QCommandLineOption testOpt(QStringLiteral("selftest"), QStringLiteral("Check the controls against the engine and quit (for tests)."));
    QCommandLineOption walkOpt(QStringLiteral("exercise"), QStringLiteral("Render at actual size, then apply the look to the folder, and quit (for tests)."));
    parser.addOptions({recipeOpt, setOpt, renderOpt, shotOpt, tabOpt, showOpt, testOpt, walkOpt});
    parser.process(app);

    MainWindow window;
    if (parser.isSet(testOpt)) return window.selftest() ? 0 : 1;
    if (parser.isSet(recipeOpt) && !window.loadRecipeFile(parser.value(recipeOpt))) {
        if (parser.isSet(renderOpt)) return 1;
    }
    if (parser.isSet(setOpt)) {
        const QString note = window.applyRecipe(parser.values(setOpt).join(QLatin1Char('\n')));
        if (!note.isEmpty()) { fprintf(stderr, "polajuice-qt: %s\n", note.toUtf8().constData()); if (parser.isSet(renderOpt)) return 1; }
    }
    if (parser.isSet(tabOpt))
        if (QTabWidget *tabs = window.findChild<QTabWidget *>()) tabs->setCurrentIndex(parser.value(tabOpt).toInt());
    window.show();
    if (parser.isSet(renderOpt)) window.renderTo(parser.value(renderOpt));
    if (parser.isSet(shotOpt)) window.screenshotAfterRender(parser.value(shotOpt), parser.value(showOpt));
    if (parser.isSet(walkOpt)) window.exercise();
    if (!parser.positionalArguments().isEmpty()) window.open(parser.positionalArguments().first());
    else if (parser.isSet(renderOpt) || parser.isSet(shotOpt) || parser.isSet(walkOpt)) { fprintf(stderr, "polajuice-qt: a photograph is needed for that\n"); return 1; }
    return app.exec();
}

#include "polajuice_qt.moc"
