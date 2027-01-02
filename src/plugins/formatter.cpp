#include "plugins/formatter.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTimer>

#ifdef HYPRFM_WORKERS
#include <QJSEngine>
#include <seccomp.h>
#include <sys/resource.h>
#include <sys/prctl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace {
constexpr int requestLimit = 32768;
constexpr int responseLimit = 2048;

bool validText(const QString &s)
{
    if (s.isEmpty() || s.size() > 160 || s.count('\n') > 5)
        return false;
    if (!s.isValidUtf16())
        return false;
    for (const auto c : s.toUcs4()) {
        if (c != '\n' && (!QChar::isPrint(c) || QChar::category(c) == QChar::Other_Format))
            return false;
    }
    return true;
}

#ifdef HYPRFM_WORKERS
bool confine()
{
    const rlimit memory{512 * 1024 * 1024, 512 * 1024 * 1024};
    const rlimit cpu{1, 1};
    const rlimit zero{0, 0};
    if (setrlimit(RLIMIT_AS, &memory) || setrlimit(RLIMIT_CPU, &cpu)
        || setrlimit(RLIMIT_CORE, &zero) || prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0))
        return false;
    auto filter = seccomp_init(SCMP_ACT_ERRNO(EPERM));
    if (!filter)
        return false;
    int rc = seccomp_attr_set(filter, SCMP_FLTATR_CTL_TSYNC, 1);
    for (int call : {SCMP_SYS(exit), SCMP_SYS(exit_group), SCMP_SYS(rt_sigreturn),
                     SCMP_SYS(rt_sigprocmask), SCMP_SYS(futex), SCMP_SYS(clock_gettime),
                     SCMP_SYS(getpid), SCMP_SYS(gettid), SCMP_SYS(brk), SCMP_SYS(munmap),
                     SCMP_SYS(madvise), SCMP_SYS(getrandom)})
        rc |= seccomp_rule_add(filter, SCMP_ACT_ALLOW, call, 0);
    rc |= seccomp_rule_add(filter, SCMP_ACT_ALLOW, SCMP_SYS(read), 1, SCMP_A0(SCMP_CMP_EQ, 0));
    rc |= seccomp_rule_add(filter, SCMP_ACT_ALLOW, SCMP_SYS(write), 1, SCMP_A0(SCMP_CMP_EQ, 1));
    rc |= seccomp_rule_add(filter, SCMP_ACT_ALLOW, SCMP_SYS(mmap), 2,
        SCMP_A2(SCMP_CMP_MASKED_EQ, PROT_EXEC, 0),
        SCMP_A3(SCMP_CMP_MASKED_EQ, MAP_ANONYMOUS, MAP_ANONYMOUS));
    rc |= seccomp_rule_add(filter, SCMP_ACT_ALLOW, SCMP_SYS(mprotect), 1,
        SCMP_A2(SCMP_CMP_MASKED_EQ, PROT_EXEC, 0));
    const bool ok = !rc && seccomp_load(filter) == 0;
    seccomp_release(filter);
    return ok;
}
#endif
}

int Formatter::worker()
{
#ifndef HYPRFM_WORKERS
    return 77;
#else
    // Initialize the interpreter before locking down the process. Read no
    // untrusted bytes until the kernel has accepted every restriction.
    qputenv("QV4_FORCE_INTERPRETER", "1");
    QJSEngine engine;
    if (!confine())
        return 77;
    QByteArray frame;
    char buf[4096];
    while (true) {
        const auto n = ::read(0, buf, sizeof(buf));
        if (!n) break;
        if (n < 0 || frame.size() + n > requestLimit) return 2;
        frame.append(buf, n);
    }
    const auto request = QJsonDocument::fromJson(frame).object();
    const auto names = request["names"].toArray();
    const auto program = request["format"].toString();
    if (request["api"] != QJsonValue(1) || names.isEmpty() || names.size() > 100
        || program.isEmpty() || program.size() > 2048)
        return 2;
    QStringList input;
    for (const auto &name : names) {
        if (!name.isString() || name.toString().contains('/')) return 2;
        input << name.toString();
    }
    auto fn = engine.evaluate("(" + program + "\n)");
    if (!fn.isCallable()) return 3;
    const auto output = fn.call({engine.toScriptValue(input)});
    if (!output.isString() || !validText(output.toString())) return 3;
    const auto reply = QJsonDocument(QJsonObject{{"api", 1}, {"text", output.toString()}})
                           .toJson(QJsonDocument::Compact);
    return ::write(1, reply.constData(), reply.size()) == reply.size() ? 0 : 4;
#endif
}

Formatter::Formatter(const QJsonArray &plugins, QObject *parent, Approval approved)
    : QObject(parent), m_approved(std::move(approved))
{
    for (const auto &value : plugins) {
        const auto entry = value.toObject();
        if (entry["enabled"].toBool() && entry["community"].toBool() && entry.contains("format")) {
            m_programs.insert(entry["id"].toString(), entry["format"].toString());
            m_digests.insert(entry["id"].toString(), entry["digest"].toString());
        }
    }
}

void Formatter::checkPermission()
{
    if (m_process && !m_approved(m_current, m_digests.value(m_current)))
        cancel();
}

void Formatter::cancel()
{
    if (m_process) {
        auto *child = m_process;
        m_process = nullptr;
        child->disconnect(this);
        child->kill();
        child->deleteLater();
    }
}

void Formatter::request(const QString &id, const QStringList &paths)
{
    if (m_process || !m_programs.contains(id) || m_failed.contains(id)
        || !m_approved || !m_approved(id, m_digests.value(id))) {
        emit failed("Formatter unavailable or busy. Restart to retry a failed formatter.");
        return;
    }
    if (paths.isEmpty() || paths.size() > 100) {
        emit failed("Select between 1 and 100 files.");
        return;
    }
    QJsonArray names;
    for (const auto &path : paths)
        names.append(QFileInfo(path).fileName());
    const auto request = QJsonDocument(QJsonObject{{"api", 1}, {"names", names},
        {"format", m_programs.value(id)}}).toJson(QJsonDocument::Compact);
    if (request.size() > requestLimit) {
        emit failed("Selection is too large for the formatter.");
        return;
    }
    auto *child = new QProcess(this);
    m_current = id;
    m_process = child;
    child->setWorkingDirectory("/");
    QProcessEnvironment environment;
    environment.insert("LANG", "C.UTF-8");
    child->setProcessEnvironment(environment);
    child->setStandardErrorFile(QProcess::nullDevice());
#ifdef HYPRFM_WORKERS
    child->setUnixProcessParameters(QProcess::UnixProcessFlag::CloseFileDescriptors);
#endif
    auto fail = [this, id, child]() {
        if (m_process != child) return;
        m_failed.insert(id);
        cancel();
        emit failed("Formatter failed, timed out, or could not be isolated.");
    };
    connect(child, &QProcess::errorOccurred, this, [fail](auto) { fail(); });
    connect(child, &QProcess::readyReadStandardOutput, this, [child, fail] {
        if (child->bytesAvailable() > responseLimit) fail();
    });
    connect(child, &QProcess::finished, this, [this, child, fail](int code, auto status) {
        checkPermission();
        if (m_process != child) return;
        if (status == QProcess::NormalExit && code == 3) {
            m_process = nullptr;
            child->deleteLater();
            emit failed("Formatter must return printable text within 160 characters and six lines.");
            return;
        }
        const auto bytes = child->readAllStandardOutput();
        const auto reply = QJsonDocument::fromJson(bytes).object();
        const auto text = reply["text"].toString();
        if (code || status != QProcess::NormalExit || bytes.size() > responseLimit
            || reply.size() != 2 || reply["api"] != QJsonValue(1) || !validText(text)) {
            fail();
            return;
        }
        m_process = nullptr;
        child->deleteLater();
        emit ready(text);
    });
    QTimer::singleShot(2000, child, fail);
    child->start(QCoreApplication::applicationFilePath(), {"--formatter-worker"});
    child->write(request);
    child->closeWriteChannel();
}
