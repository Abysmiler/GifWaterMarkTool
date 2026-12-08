#include "appupdater.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxyFactory>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>
#include <QSettings>
#include <QTemporaryFile>
#include <QTimer>

namespace {

const char *kDefaultBase = "https://github.com/Abysmiler/GifWaterMarkTool/releases";
const char *kManifestName = "install-manifest.txt";
const char *kMainExe = "GifWaterMarkTool.exe";
const char *kUpdaterExe = "gwm-updater.exe";
// gwm-updater 的事务标记（与 updater/main.cpp 的 kIncomplete 对应）：存在说明上次更新中断或回滚未完成
const char *kIncompleteMarker = "/.gwm-backup/INCOMPLETE";
const qint64 kMaxPackage = 1024LL * 1024 * 1024;   // 1 GB：防清单写错把磁盘写满
const qint64 kDayMs = 24LL * 3600 * 1000;
const qint64 kAutoCheckSlackMs = 4LL * 3600 * 1000;   // 到期判定提前 4 小时（「每天」即满 20 小时）
const char *kAutoCheckDaysKey = "update/autoCheckDays";

// x.y.z（可带前缀 v），各段 0~99999
bool parseVersion(const QString &s, int out[3])
{
    static const QRegularExpression re(QStringLiteral("^v?(\\d{1,5})\\.(\\d{1,5})\\.(\\d{1,5})$"));
    const auto m = re.match(s.trimmed());
    if (!m.hasMatch())
        return false;
    for (int i = 0; i < 3; ++i)
        out[i] = m.captured(i + 1).toInt();
    return true;
}

} // namespace

AppUpdater::AppUpdater(QObject *parent)
    : QObject(parent), m_base(QString::fromLatin1(kDefaultBase)),
      m_installDir(QCoreApplication::applicationDirPath())
{
    // 跟随系统代理（如 Clash 的「系统代理」），直连 GitHub 常不稳定
    QNetworkProxyFactory::setUseSystemConfiguration(true);
    m_nam = new QNetworkAccessManager(this);
    // 读不成整数（被手改坏）按默认「每天」，不能当成 0（关闭）
    bool ok = false;
    const int days = QSettings().value(QLatin1String(kAutoCheckDaysKey), 1).toInt(&ok);
    m_autoCheckDays = ok ? normalizeAutoCheckDays(days) : 1;
}

AppUpdater::~AppUpdater()
{
    if (m_reply)
        m_reply->abort();
    if (m_tar && m_tar->state() != QProcess::NotRunning)
        m_tar->kill();
}

QString AppUpdater::currentVersion() const
{
    return QCoreApplication::applicationVersion();
}

QString AppUpdater::releasePageUrl() const
{
    return m_base + QStringLiteral("/latest");
}

QVariantList AppUpdater::changelog() const
{
    QFile f(QStringLiteral(":/gwm/changelog.json"));
    if (!f.open(QIODevice::ReadOnly)) {
        qWarning("[update] 内嵌更新日志缺失");
        return {};
    }
    return QJsonDocument::fromJson(f.readAll()).array().toVariantList();
}

void AppUpdater::setReleasesBase(const QString &v)
{
    QString b = v;
    while (b.endsWith(QLatin1Char('/')))
        b.chop(1);
    if (m_base != b) { m_base = b; emit configChanged(); }
}

void AppUpdater::setInstallDir(const QString &v)
{
    if (m_installDir != v) { m_installDir = v; emit configChanged(); emit stateChanged(); }
}

void AppUpdater::setAutoCheckDays(int days)
{
    days = normalizeAutoCheckDays(days);
    if (m_autoCheckDays == days)
        return;
    m_autoCheckDays = days;
    QSettings().setValue(QLatin1String(kAutoCheckDaysKey), days);
    emit autoCheckDaysChanged();
}

QString AppUpdater::workDir() const { return m_installDir + QStringLiteral("/.gwm-update"); }
QString AppUpdater::payloadDir() const { return workDir() + QStringLiteral("/payload"); }

QString AppUpdater::installBlockReason() const
{
    if (!QFileInfo::exists(m_installDir + QLatin1Char('/') + QLatin1String(kManifestName)))
        return tr("当前不是从安装包运行（开发构建），请到发布页下载");
    if (QFileInfo::exists(m_installDir + QLatin1String(kIncompleteMarker)))
        return tr("上次更新没有完成，旧文件备份保留在程序目录的 .gwm-backup 里，请到发布页重新下载安装");
    QTemporaryFile probe(m_installDir + QStringLiteral("/.gwm-write-test-XXXXXX"));
    if (!probe.open())
        return tr("程序所在文件夹没有写入权限，请到发布页下载后手动替换");
    return QString();
}

int AppUpdater::compareVersions(const QString &a, const QString &b)
{
    int x[3], y[3];
    if (!parseVersion(a, x) || !parseVersion(b, y))
        return -2;
    for (int i = 0; i < 3; ++i)
        if (x[i] != y[i])
            return x[i] > y[i] ? 1 : -1;
    return 0;
}

bool AppUpdater::isDueForAutoCheck(qint64 lastMs, qint64 nowMs, int intervalDays)
{
    if (intervalDays <= 0)
        return false;
    const qint64 interval = intervalDays * kDayMs - kAutoCheckSlackMs;
    return lastMs <= 0 || nowMs < lastMs || nowMs - lastMs >= interval;
}

int AppUpdater::normalizeAutoCheckDays(int days)
{
    return (days == 0 || days == 7) ? days : 1;
}

bool AppUpdater::parseManifest(const QByteArray &json, Manifest &out, QString &why)
{
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        why = QStringLiteral("清单不是有效的 JSON");
        return false;
    }
    const QJsonObject o = doc.object();
    int v[3];
    out.version = o.value(QStringLiteral("version")).toString();
    if (!parseVersion(out.version, v)) {
        why = QStringLiteral("清单版本号格式不对：%1").arg(out.version.left(40));
        return false;
    }
    out.version = QStringLiteral("%1.%2.%3").arg(v[0]).arg(v[1]).arg(v[2]);
    static const QRegularExpression assetRe(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._-]{0,120}\\.zip$"));
    out.asset = o.value(QStringLiteral("asset")).toString();
    if (!assetRe.match(out.asset).hasMatch()) {
        why = QStringLiteral("清单里的安装包文件名不合法");
        return false;
    }
    out.size = qint64(o.value(QStringLiteral("size")).toDouble(-1));
    if (out.size <= 0 || out.size > kMaxPackage) {
        why = QStringLiteral("清单里的安装包大小不合法");
        return false;
    }
    static const QRegularExpression shaRe(QStringLiteral("^[0-9a-fA-F]{64}$"));
    out.sha256 = o.value(QStringLiteral("sha256")).toString().toLower();
    if (!shaRe.match(out.sha256).hasMatch()) {
        why = QStringLiteral("清单里的校验值不合法");
        return false;
    }
    out.date = o.value(QStringLiteral("date")).toString().left(20);
    out.notes.clear();
    for (const QJsonValue &n : o.value(QStringLiteral("notes")).toArray())
        if (n.isString() && out.notes.size() < 30)
            out.notes << n.toString().left(300);
    return true;
}

void AppUpdater::setState(State s, const QString &err)
{
    m_error = err;
    m_state = s;
    emit stateChanged();
}

void AppUpdater::setProgress(int p)
{
    if (m_progress != p) { m_progress = p; emit progressChanged(); }
}

void AppUpdater::fail(const QString &msg)
{
    qWarning("[update] %s", qUtf8Printable(msg));
    if (m_part.isOpen())
        m_part.close();
    QDir(workDir()).removeRecursively();
    setState(Error, msg);
}

QNetworkReply *AppUpdater::get(const QUrl &url, int timeoutMs)
{
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader,
                  QStringLiteral("GifWaterMarkTool/%1").arg(currentVersion()));
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setTransferTimeout(timeoutMs);   // 这段时间内收不到任何数据即中止
    return m_nam->get(req);
}

void AppUpdater::scheduleStartup(int delayMs)
{
    QTimer::singleShot(qMax(0, delayMs), this, &AppUpdater::startup);
}

void AppUpdater::startup()
{
    // 上次更新留下的工作目录与备份：本次能启动说明已不再需要。
    // 例外：事务标记还在（更新中断或回滚未完成），备份是唯一的恢复副本，保留不删
    QDir(workDir()).removeRecursively();
    if (QFileInfo::exists(m_installDir + QLatin1String(kIncompleteMarker)))
        qWarning("[update] 上次更新未完成，保留 .gwm-backup 备份；自动更新暂停，需从发布页重新安装");
    else
        QDir(m_installDir + QStringLiteral("/.gwm-backup")).removeRecursively();
    const QDir tmp(QDir::tempPath());
    for (const QString &f : tmp.entryList({QStringLiteral("gwm-updater-*.exe")}, QDir::Files))
        QFile::remove(tmp.filePath(f));

    QSettings s;
    const QString last = s.value(QStringLiteral("update/lastRunVersion")).toString();
    const QString cur = currentVersion();
    s.setValue(QStringLiteral("update/lastRunVersion"), cur);
    if (!last.isEmpty() && compareVersions(cur, last) == 1) {
        qDebug("[update] 已从 v%s 更新到 v%s", qUtf8Printable(last), qUtf8Printable(cur));
        emit justUpdated(last, cur);
    }
    const qint64 lastCheck = s.value(QStringLiteral("update/lastCheckMs"), 0).toLongLong();
    if (m_autoCheckDays <= 0)
        qDebug("[update] 已关闭自动检查");
    else if (isDueForAutoCheck(lastCheck, QDateTime::currentMSecsSinceEpoch(), m_autoCheckDays))
        check(true);
}

void AppUpdater::check(bool silent)
{
    // 自动检查进行中又点了手动检查：不重复请求，但结果改为告知用户
    if (m_state == Checking && !silent)
        m_silent = false;
    if (m_state == Checking || m_state == Downloading || m_state == Installing)
        return;
    m_silent = silent;
    setState(Checking);
    m_reply = get(QUrl(m_base + QStringLiteral("/latest/download/latest.json")), 20000);
    connect(m_reply, &QNetworkReply::finished, this, &AppUpdater::onManifestFinished);
}

void AppUpdater::onManifestFinished()
{
    QNetworkReply *r = m_reply;
    r->deleteLater();
    const int http = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray body = r->error() == QNetworkReply::NoError ? r->read(256 * 1024) : QByteArray();

    QString err;
    Manifest m;
    if (http == 404)
        err = tr("还没有发布可自动更新的版本");
    else if (r->error() != QNetworkReply::NoError)
        err = tr("无法连接 GitHub，请确认代理已开启（%1）").arg(r->errorString());
    else if (!parseManifest(body, m, err))
        err = tr("更新信息有误：%1").arg(err);

    if (err.isEmpty() || http == 404) {
        QSettings().setValue(QStringLiteral("update/lastCheckMs"), QDateTime::currentMSecsSinceEpoch());
    }
    if (!err.isEmpty()) {
        qWarning("[update] 检查失败：%s", qUtf8Printable(err));
        if (m_silent) setState(Idle); else setState(Error, err);
        return;
    }

    const int cmp = compareVersions(m.version, currentVersion());
    qDebug("[update] 本机 v%s，最新 v%s", qUtf8Printable(currentVersion()), qUtf8Printable(m.version));
    if (cmp <= 0) {
        setState(m_silent ? Idle : UpToDate);
        return;
    }
    m_latest = m.version;
    m_date = m.date;
    m_notes = m.notes;
    m_asset = m.asset;
    m_size = m.size;
    m_sha256 = m.sha256;
    emit infoChanged();
    setProgress(0);
    setState(Available);
}

void AppUpdater::download()
{
    if (m_asset.isEmpty() || (m_state != Available && m_state != Error))
        return;
    const QString block = installBlockReason();
    if (!block.isEmpty()) {
        setState(Error, block);
        return;
    }
    QDir(workDir()).removeRecursively();
    if (!QDir().mkpath(workDir())) {
        fail(tr("无法创建下载目录"));
        return;
    }
    m_part.setFileName(workDir() + QLatin1Char('/') + m_asset + QStringLiteral(".part"));
    if (!m_part.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        fail(tr("无法写入下载文件：%1").arg(m_part.errorString()));
        return;
    }
    m_hash.reset();
    m_received = 0;
    setProgress(0);
    setState(Downloading);
    // 下载地址由固定前缀拼出，清单只提供已校验的版本号与文件名
    const QUrl url(m_base + QStringLiteral("/download/v%1/%2").arg(m_latest, m_asset));
    qDebug("[update] 下载 %s", qUtf8Printable(url.toString()));
    m_reply = get(url, 30000);
    connect(m_reply, &QNetworkReply::readyRead, this, &AppUpdater::onDownloadReadyRead);
    connect(m_reply, &QNetworkReply::finished, this, &AppUpdater::onDownloadFinished);
}

void AppUpdater::onDownloadReadyRead()
{
    const QByteArray chunk = m_reply->readAll();
    if (chunk.isEmpty())
        return;
    // 只认最终 200 响应的正文（跳转响应没有正文）
    m_received += chunk.size();
    if (m_received > m_size) {
        m_reply->abort();
        return;
    }
    if (m_part.write(chunk) != chunk.size()) {
        m_reply->abort();
        return;
    }
    m_hash.addData(chunk);
    setProgress(int(m_received * 100 / m_size));
}

void AppUpdater::onDownloadFinished()
{
    QNetworkReply *r = m_reply;
    r->deleteLater();
    if (m_state != Downloading)   // 已取消
        return;
    if (m_part.isOpen() && r->bytesAvailable() > 0)
        onDownloadReadyRead();
    const bool writeFailed = m_part.error() != QFileDevice::NoError;
    m_part.close();

    if (m_received > m_size) {
        fail(tr("下载的文件比预期大，已丢弃"));
        return;
    }
    if (writeFailed) {
        fail(tr("写入下载文件失败（磁盘空间不足？）"));
        return;
    }
    if (r->error() != QNetworkReply::NoError) {
        fail(tr("下载失败：%1").arg(r->errorString()));
        return;
    }
    if (m_received != m_size) {
        fail(tr("下载不完整（%1 / %2 字节）").arg(m_received).arg(m_size));
        return;
    }
    if (QString::fromLatin1(m_hash.result().toHex()) != m_sha256) {
        fail(tr("下载的文件校验失败，已丢弃"));
        return;
    }
    const QString zip = workDir() + QLatin1Char('/') + m_asset;
    if (!m_part.rename(zip)) {
        fail(tr("无法保存下载文件"));
        return;
    }
    setProgress(100);
    extract();
}

void AppUpdater::extract()
{
    // Windows 10 1803 起自带的 bsdtar：拒绝绝对路径与 .. 条目，可安全解 zip；用系统目录全路径，不查 PATH
    const QString tar = qEnvironmentVariable("SystemRoot", QStringLiteral("C:/Windows")) + QStringLiteral("/System32/tar.exe");
    if (!QFileInfo::exists(tar)) {
        fail(tr("系统缺少 tar.exe，无法解压（需 Windows 10 1803 及以上）"));
        return;
    }
    if (!QDir().mkpath(payloadDir())) {
        fail(tr("无法创建解压目录"));
        return;
    }
    if (!m_tar) {
        m_tar = new QProcess(this);
        connect(m_tar, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                this, [this](int code, QProcess::ExitStatus) { onExtractFinished(code); });
        connect(m_tar, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
            if (e == QProcess::FailedToStart) onExtractFinished(-1);
        });
    }
    m_tar->setProgram(tar);
    m_tar->setArguments({QStringLiteral("-xf"), workDir() + QLatin1Char('/') + m_asset,
                         QStringLiteral("-C"), payloadDir()});
    m_tar->start();
}

void AppUpdater::onExtractFinished(int exitCode)
{
    if (m_state != Downloading)   // 已取消
        return;
    if (exitCode != 0) {
        fail(tr("解压安装包失败"));
        return;
    }
    for (const char *f : {kManifestName, kMainExe, kUpdaterExe}) {
        if (!QFileInfo::exists(payloadDir() + QLatin1Char('/') + QLatin1String(f))) {
            fail(tr("安装包不完整（缺少 %1）").arg(QLatin1String(f)));
            return;
        }
    }
    QFile::remove(workDir() + QLatin1Char('/') + m_asset);   // 解压后 zip 不再需要
    qDebug("[update] v%s 已下载并校验，等待安装", qUtf8Printable(m_latest));
    setState(Ready);
}

void AppUpdater::cancel()
{
    if (m_state == Downloading) {
        setState(Available);   // 先改状态，finished 回调据此识别为取消
        if (m_reply)
            m_reply->abort();
        if (m_tar && m_tar->state() != QProcess::NotRunning)
            m_tar->kill();
        if (m_part.isOpen())
            m_part.close();
        QDir(workDir()).removeRecursively();
        setProgress(0);
    } else if (m_state == Ready) {
        QDir(workDir()).removeRecursively();
        setState(Available);
    }
}

bool AppUpdater::install()
{
    if (m_state != Ready)
        return false;
    const QString block = installBlockReason();
    if (!block.isEmpty()) {
        setState(Error, block);
        return false;
    }
    // 助手从临时目录运行：安装目录里的 gwm-updater.exe 也要被替换
    const QString helper = QDir::tempPath() + QStringLiteral("/gwm-updater-%1.exe").arg(QCoreApplication::applicationPid());
    QFile::remove(helper);
    if (!QFile::copy(payloadDir() + QLatin1Char('/') + QLatin1String(kUpdaterExe), helper)) {
        fail(tr("无法准备更新程序"));
        return false;
    }
    const QStringList args{
        QStringLiteral("--pid"), QString::number(QCoreApplication::applicationPid()),
        QStringLiteral("--source"), QDir::toNativeSeparators(payloadDir()),
        QStringLiteral("--target"), QDir::toNativeSeparators(m_installDir),
        QStringLiteral("--launch"), QString::fromLatin1(kMainExe),
        QStringLiteral("--log"), QDir::toNativeSeparators(m_installDir + QStringLiteral("/gwm-update.log")),
    };
    if (!QProcess::startDetached(helper, args, QDir::tempPath())) {
        QFile::remove(helper);
        fail(tr("无法启动更新程序"));
        return false;
    }
    qDebug("[update] 已启动更新程序，退出以完成 v%s 的安装", qUtf8Printable(m_latest));
    setState(Installing);
    QSettings().sync();
    QTimer::singleShot(0, qApp, &QCoreApplication::quit);
    return true;
}

void AppUpdater::openReleasePage() const
{
    QDesktopServices::openUrl(QUrl(releasePageUrl()));
}
