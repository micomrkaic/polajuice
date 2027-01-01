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
    PjImage *preview = nullptr;      /* made and used by the worker only */
    size_t previewDim = 0;
    QString path;
    bool raw = false;
    size_t width = 0, height = 0;
    ~Source() { pj_image_free(full); pj_image_free(preview); }
};
typedef std::shared_ptr<Source> SourcePtr;
Q_DECLARE_METATYPE(SourcePtr)

struct Rendered {
    quint64 generation = 0;
    QImage image, original;          /* original only when the preview was rebuilt */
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
    enum Kind { Load, Render, Export, Batch } kind = Render;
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

protected:
    void run() override
    {
        for (;;) {
            Job job;
            {
                QMutexLocker lock(&mutex);
                while (!quit && queue.empty() && !haveLatest) wake.wait(&mutex);
                if (quit) return;
                if (!queue.empty()) { job = queue.front(); queue.pop_front(); }
                else { job = latest; haveLatest = false; latest = Job(); }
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
        const PjImage *in = s->full;
        if (job.maxDim && (s->width > job.maxDim || s->height > job.maxDim)) {
            if (!s->preview || s->previewDim != job.maxDim) {
                /* a small copy of the source, kept: the look changes far
                 * more often than the size of the window */
                pj_image_free(s->preview);
                s->preview = pj_image_new(s->width, s->height, &e);
                if (s->preview) {
                    memcpy(pj_image_pixels(s->preview), pj_image_pixels_const(s->full), s->width * s->height * 3 * sizeof(float));
                    pj_image_copy_flags(s->preview, s->full);
                    s->preview = pj_image_downscale(s->preview, job.maxDim, &e);
                }
                s->previewDim = job.maxDim;
                if (s->preview) r.original = original(s->preview);
            }
            in = s->preview;
        } else if (s->previewDim != (size_t)-1) {
            s->previewDim = (size_t)-1;      /* the full frame is the preview */
            pj_image_free(s->preview);
            s->preview = nullptr;
            r.original = original(s->full);
        }
        Look look;
        if (!in) r.error = QString::fromUtf8(e.message);
        else if (build(&look, job.params, &r.error)) {
            PjImage *out = look_render(&look, in, 0, &e);
            if (!out) r.error = QString::fromUtf8(e.message);
            else {
                r.image = toQImage(out);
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
    }
    void setImages(const QImage &after, const QImage &before)
    {
        if (!after.isNull()) shown = QPixmap::fromImage(after);
        if (!before.isNull()) source = QPixmap::fromImage(before);
        update();
    }
    void clear() { shown = source = QPixmap(); hint.clear(); update(); }
    void setHint(const QString &text) { hint = text; update(); }
    void showOriginal(bool on) { original = on; update(); }
    void setActualSize(bool on) { actual = on; pan = QPointF(0, 0); update(); }
    bool actualSize() const { return actual; }
    QSize imageSize() const { return shown.size(); }

signals:
    void dropped(QString path);
    void resized();

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.fillRect(rect(), QColor(38, 36, 33));
        const QPixmap &pm = original && !source.isNull() ? source : shown;
        if (pm.isNull()) {
            p.setPen(QColor(170, 166, 158));
            p.drawText(rect(), Qt::AlignCenter, hint.isEmpty() ? tr("Open a photograph (Ctrl+O), or drop one here") : hint);
            return;
        }
        QRectF target;
        if (actual) {
            /* one picture pixel to one screen pixel, dragged about */
            QSizeF s = shown.size();
            QPointF origin((width() - s.width()) / 2.0, (height() - s.height()) / 2.0);
            if (s.width() > width()) origin.setX(qBound(width() - s.width(), pan.x() + origin.x(), 0.0));
            if (s.height() > height()) origin.setY(qBound(height() - s.height(), pan.y() + origin.y(), 0.0));
            target = QRectF(origin, s);
        } else {
            QSizeF s = QSizeF(shown.isNull() ? pm.size() : shown.size()).scaled(size(), Qt::KeepAspectRatio);
            target = QRectF(QPointF((width() - s.width()) / 2.0, (height() - s.height()) / 2.0), s);
        }
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        p.drawPixmap(target, pm, QRectF(pm.rect()));
        if (original && !source.isNull()) {
            p.setPen(Qt::white);
            p.drawText(target.adjusted(8, 6, 0, 0).toRect(), Qt::AlignLeft | Qt::AlignTop, tr("original"));
        }
    }
    void resizeEvent(QResizeEvent *) override { emit resized(); }
    void mousePressEvent(QMouseEvent *e) override { last = eventPos(e); }
    void mouseMoveEvent(QMouseEvent *e) override
    {
        if (!actual || !(e->buttons() & Qt::LeftButton)) return;
        pan += eventPos(e) - last;
        last = eventPos(e);
        update();
    }
    void dragEnterEvent(QDragEnterEvent *e) override { if (e->mimeData()->hasUrls()) e->acceptProposedAction(); }
    void dropEvent(QDropEvent *e) override
    {
        const QList<QUrl> urls = e->mimeData()->urls();
        if (!urls.isEmpty() && urls.first().isLocalFile()) emit dropped(urls.first().toLocalFile());
    }

private:
    QPixmap shown, source;
    QString hint;
    bool original = false, actual = false;
    QPointF pan, last;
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
    void screenshotAfterRender(const QString &out) { shotPath = out; failFast = true; }

signals:
    void firstRender();
    void renderDone();
    void exportFinished(bool ok);
    void batchFinished(int written, int failed);

protected:
    void dragEnterEvent(QDragEnterEvent *e) override { if (e->mimeData()->hasUrls()) e->acceptProposedAction(); }
    void dropEvent(QDropEvent *e) override
    {
        const QList<QUrl> urls = e->mimeData()->urls();
        if (!urls.isEmpty() && urls.first().isLocalFile()) open(urls.first().toLocalFile());
    }
    void keyPressEvent(QKeyEvent *e) override
    {
        if (e->key() == Qt::Key_Backslash && !e->isAutoRepeat()) view->showOriginal(true);
        else QMainWindow::keyPressEvent(e);
    }
    void keyReleaseEvent(QKeyEvent *e) override
    {
        if (e->key() == Qt::Key_Backslash && !e->isAutoRepeat()) view->showOriginal(false);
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
        column->addWidget(view, 1);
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

        originalAct = act(viewMenu, tr("&Original"), QKeySequence(), tr("Show the file as it came (or hold the \\ key)"), [this]() { view->showOriginal(originalAct->isChecked()); });
        originalAct->setCheckable(true);
        actualAct = act(viewMenu, tr("&Actual size (1:1)"), QKeySequence(tr("Ctrl+1")), tr("One picture pixel to one screen pixel, rendered at full size: the honest view of grain and sharpness. Drag to move about"), [this]() {
            view->setActualSize(actualAct->isChecked());
            schedule();
        });
        actualAct->setCheckable(true);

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
        bar->addAction(originalAct);
        bar->addAction(actualAct);
        bar->addSeparator();
        bar->addAction(loadAct);
        bar->addAction(saveAct);
        bar->addAction(copyAct);
        bar->addSeparator();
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
        view->clear();
        view->setHint(tr("rendering ..."));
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
        view->setImages(r.image, r.original);
        histogram->setImage(r.image);
        clipping->setText(histogram->summary());
        graph->setCurve(r);
        lastRecipe = r.recipe;
        timing->setText(tr("%1 × %2 in %3 s").arg(r.image.width()).arg(r.image.height()).arg(r.ms / 1000.0, 0, 'f', 2));
        if (complaining) { complaining = false; statusBar()->clearMessage(); }
        if (!rendered) { rendered = true; emit firstRender(); }
        emit renderDone();
        if (!shotPath.isEmpty()) {
            const QString path = shotPath;
            shotPath.clear();
            QTimer::singleShot(150, this, [this, path]() { grab().save(path); QCoreApplication::exit(0); });
        }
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
    QString lastRecipe, folder, shotPath;
    QTimer renderTimer, undoTimer, thumbTimer;
    QStringList undoStack;
    int undoIndex = -1;
    std::vector<Spec> extra;

    ImageView *view = nullptr;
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
    QAction *undoAct = nullptr, *redoAct = nullptr, *exportAct = nullptr, *batchAct = nullptr, *originalAct = nullptr, *actualAct = nullptr;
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

/* the paths a dialog would lead to, walked without one: a full-size
 * render at actual size, the original, then the folder through the look */
void MainWindow::exercise()
{
    failFast = true;
    connect(this, &MainWindow::batchFinished, this, [](int written, int failed) { QCoreApplication::exit(written > 0 && failed == 0 ? 0 : 1); });
    connect(this, &MainWindow::renderDone, this, [this]() {
        static int step = 0;
        if (++step == 1) {
            actualAct->setChecked(true);
            view->setActualSize(true);
            render();
        } else if (step == 2) {
            if (view->imageSize().width() < (int)source->width / 2) { fprintf(stderr, "polajuice-qt: actual size is not the full render\n"); QCoreApplication::exit(1); return; }
            originalAct->setChecked(true);
            view->showOriginal(true);
            view->grab();
            view->showOriginal(false);
            QStringList files;
            for (int i = 0; i < strip->count(); ++i) files << strip->item(i)->data(Qt::UserRole).toString();
            if (files.isEmpty()) files << source->path;
            batchFiles(files);
        }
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

    /* an instant camera takes no development */
    camera->setCurrentIndex(camera->findData(QByteArray("polaroid-600")));
    CHECK(!develop->isEnabled(), "an instant camera's development");
    fprintf(stderr, "polajuice-qt selftest: controls, recipe, command, lens, undo and tone handles agree with the engine\n");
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
    QCommandLineOption testOpt(QStringLiteral("selftest"), QStringLiteral("Check the controls against the engine and quit (for tests)."));
    QCommandLineOption walkOpt(QStringLiteral("exercise"), QStringLiteral("Render at actual size, then apply the look to the folder, and quit (for tests)."));
    parser.addOptions({recipeOpt, setOpt, renderOpt, shotOpt, tabOpt, testOpt, walkOpt});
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
    if (parser.isSet(shotOpt)) window.screenshotAfterRender(parser.value(shotOpt));
    if (parser.isSet(walkOpt)) window.exercise();
    if (!parser.positionalArguments().isEmpty()) window.open(parser.positionalArguments().first());
    else if (parser.isSet(renderOpt) || parser.isSet(shotOpt) || parser.isSet(walkOpt)) { fprintf(stderr, "polajuice-qt: a photograph is needed for that\n"); return 1; }
    return app.exec();
}

#include "polajuice_qt.moc"
