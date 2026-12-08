#pragma once

#include <QByteArray>
#include <QCryptographicHash>
#include <QFile>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVariantList>
#include <qqml.h>

class QNetworkAccessManager;
class QNetworkReply;
class QProcess;

// 自动更新：读 GitHub Release 上的 latest.json → 比较版本 → 下载安装包并校验 → 解压 → 交给 gwm-updater 原地替换。
//
// 不走 api.github.com（经代理的共享出口 IP 常被匿名限流），改读 Release 资产：
//   清单   <releasesBase>/latest/download/latest.json
//   安装包 <releasesBase>/download/v<version>/<asset>
// 下载地址由固定前缀 + 校验过的版本号/文件名拼出，清单不能把下载指向别处。
// 工作目录都在安装目录下：.gwm-update/（下载与解压，启动时清理）、.gwm-backup/（gwm-updater 的旧文件备份）。
class AppUpdater : public QObject {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(State state READ state NOTIFY stateChanged)
    Q_PROPERTY(QString currentVersion READ currentVersion CONSTANT)
    Q_PROPERTY(QString latestVersion READ latestVersion NOTIFY infoChanged)
    Q_PROPERTY(QString releaseDate READ releaseDate NOTIFY infoChanged)
    Q_PROPERTY(QStringList notes READ notes NOTIFY infoChanged)
    Q_PROPERTY(qint64 downloadSize READ downloadSize NOTIFY infoChanged)
    Q_PROPERTY(int progress READ progress NOTIFY progressChanged)
    Q_PROPERTY(QString errorString READ errorString NOTIFY stateChanged)
    Q_PROPERTY(bool canInstall READ canInstall NOTIFY stateChanged)
    Q_PROPERTY(QString installBlockReason READ installBlockReason NOTIFY stateChanged)
    Q_PROPERTY(QString releasePageUrl READ releasePageUrl CONSTANT)
    // 内嵌的更新日志（resources/changelog.json，新到旧），设置页展示用
    Q_PROPERTY(QVariantList changelog READ changelog CONSTANT)
    // 启动时自动检查的间隔天数：1=每天、7=每 7 天、0=不自动检查（手动检查不受影响）。
    // 持久化在 update/autoCheckDays，缺省或其他值按 1 处理
    Q_PROPERTY(int autoCheckDays READ autoCheckDays WRITE setAutoCheckDays NOTIFY autoCheckDaysChanged)
    // 测试用：默认 GitHub 发布地址与本程序所在目录
    Q_PROPERTY(QString releasesBase READ releasesBase WRITE setReleasesBase NOTIFY configChanged)
    Q_PROPERTY(QString installDir READ installDir WRITE setInstallDir NOTIFY configChanged)

public:
    enum State { Idle, Checking, UpToDate, Available, Downloading, Ready, Installing, Error };
    Q_ENUM(State)

    explicit AppUpdater(QObject *parent = nullptr);
    ~AppUpdater() override;

    State state() const { return m_state; }
    QString currentVersion() const;
    QString latestVersion() const { return m_latest; }
    QString releaseDate() const { return m_date; }
    QStringList notes() const { return m_notes; }
    qint64 downloadSize() const { return m_size; }
    int progress() const { return m_progress; }
    QString errorString() const { return m_error; }
    bool canInstall() const { return installBlockReason().isEmpty(); }
    QString installBlockReason() const;
    QString releasePageUrl() const;
    QVariantList changelog() const;
    int autoCheckDays() const { return m_autoCheckDays; }
    void setAutoCheckDays(int days);
    QString releasesBase() const { return m_base; }
    void setReleasesBase(const QString &v);
    QString installDir() const { return m_installDir; }
    void setInstallDir(const QString &v);

    // 启动时调用：清理上次更新的残留；版本与上次运行不同则发 justUpdated；按 autoCheckDays 到期则静默检查
    Q_INVOKABLE void startup();
    // delayMs 后执行 startup()。用 C++ 计时器：QML Timer 跟随动画驱动，窗口不出帧（如升级后重启的窗口不在前台）时会停住
    Q_INVOKABLE void scheduleStartup(int delayMs);
    // 检查更新。silent=true 时失败只记日志、回到 Idle，不打扰用户
    Q_INVOKABLE void check(bool silent = false);
    Q_INVOKABLE void download();
    Q_INVOKABLE void cancel();
    // 启动 gwm-updater 并退出本程序；失败返回 false 并进入 Error
    Q_INVOKABLE bool install();
    Q_INVOKABLE void openReleasePage() const;

    // ---- 纯函数（供测试）----
    // 版本比较：a>b 返回 1，相等 0，a<b -1；任一不是 x.y.z（可带前缀 v）返回 -2
    static int compareVersions(const QString &a, const QString &b);
    // 是否该自动检查：intervalDays<=0 表示已关闭，永不到期；否则距上次检查满 intervalDays 天（留 4 小时余量，
    // 免得每天差不多同一时间打开时差几分钟被跳过），或时钟回拨才检查；lastMs<=0 表示从未检查
    static bool isDueForAutoCheck(qint64 lastMs, qint64 nowMs, int intervalDays);
    // 只接受 0/1/7，其他值按默认 1 处理
    static int normalizeAutoCheckDays(int days);

    struct Manifest {
        QString version, date, asset, sha256;
        QStringList notes;
        qint64 size = 0;
    };
    // 解析并校验 latest.json；不合格返回 false 并给出原因
    static bool parseManifest(const QByteArray &json, Manifest &out, QString &why);

signals:
    void stateChanged();
    void infoChanged();
    void progressChanged();
    void configChanged();
    void autoCheckDaysChanged();
    void justUpdated(const QString &fromVersion, const QString &toVersion);

private:
    void setState(State s, const QString &err = QString());
    void setProgress(int p);
    void fail(const QString &msg);
    void onManifestFinished();
    void onDownloadReadyRead();
    void onDownloadFinished();
    void extract();
    void onExtractFinished(int exitCode);
    QString workDir() const;      // <installDir>/.gwm-update
    QString payloadDir() const;   // 解压后含 install-manifest.txt 的目录
    QNetworkReply *get(const QUrl &url, int timeoutMs);

    QNetworkAccessManager *m_nam = nullptr;
    QPointer<QNetworkReply> m_reply;
    QProcess *m_tar = nullptr;
    QFile m_part;
    QCryptographicHash m_hash{QCryptographicHash::Sha256};
    qint64 m_received = 0;

    State m_state = Idle;
    bool m_silent = false;
    QString m_latest, m_date, m_asset, m_sha256, m_error;
    QStringList m_notes;
    qint64 m_size = 0;
    int m_progress = 0;
    int m_autoCheckDays = 1;
    QString m_base;
    QString m_installDir;
};
