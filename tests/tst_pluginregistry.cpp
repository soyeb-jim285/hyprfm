#include "plugins/pluginregistry.h"
#include <QtTest>

class TestPluginRegistry : public QObject
{
    Q_OBJECT

    static QJsonObject plugin(const QString &id, QJsonArray deps = {}, bool standard = true)
    {
        return {{"id", id}, {"api", 1}, {"requires", deps}, {"standard", standard}};
    }
    const QJsonArray manifests{plugin("git"), plugin("terminal"), plugin("optional", {}, false)};
    const QSet<QString> built{"git", "optional"};

private slots:
    void preferenceDiffersFromAvailability()
    {
        PluginRegistry registry(manifests, built,
            "[plugins]\nenabled=['terminal']\ndisabled=['git']", false);
        const auto entries = registry.report()["plugins"].toArray();
        QCOMPARE(entries.first().toObject()["preference"].toString(), QString("disabled"));
        QCOMPARE(entries.last().toObject()["preference"].toString(), QString("enabled"));
        QVERIFY(registry.activationOrder().isEmpty());
    }

    void legacyConfig()
    {
        PluginRegistry registry(manifests, built, "[general]\nshow_hidden=true", false);
        QCOMPARE(registry.activationOrder(), QStringList{"git"});
        QCOMPARE(registry.report()["plugins"].toArray().last().toObject()["reason"].toString(),
                 QString("not built"));
    }

    void profiles()
    {
        PluginRegistry minimal(manifests, built, "[plugins]\nprofile='minimal'\nenabled=['optional']", false);
        QCOMPARE(minimal.activationOrder(), QStringList{"optional"});
        PluginRegistry full(manifests, built, "[plugins]\nprofile='full'\ndisabled=['git']\nenabled=['git']", false);
        QCOMPARE(full.activationOrder(), QStringList{"optional"});
        PluginRegistry safe(manifests, built, "[plugins]\nprofile='full'", true);
        QVERIFY(safe.activationOrder().isEmpty());
    }

    void malformedPolicy()
    {
        for (const QByteArray &config : {"[plugins", "[plugins]\nprofile='huge'",
                                        "[plugins]\ndisabled='git'", "[plugins]\nenabled=[4]"}) {
            PluginRegistry registry(manifests, built, config, false);
            QVERIFY(registry.activationOrder().isEmpty());
            QVERIFY(!registry.report()["warnings"].toArray().isEmpty());
        }
    }

    void dependencies()
    {
        QJsonArray entries{plugin("panel", {"provider"}), plugin("provider", {}, false)};
        QSet<QString> compiled{"provider", "panel"};
        PluginRegistry registry(entries, compiled, "", false);
        QCOMPARE(registry.activationOrder(), QStringList({"provider", "panel"}));
        PluginRegistry blocked(entries, compiled, "[plugins]\ndisabled=['provider']", false);
        QVERIFY(blocked.activationOrder().isEmpty());
        PluginRegistry missing(entries, {"panel"}, "", false);
        QVERIFY(missing.activationOrder().isEmpty());
    }

    void isolatedFailures()
    {
        auto old = plugin("old");
        old["api"] = 42;
        QJsonArray entries{plugin("a", {"shared", "b"}), plugin("b", {"a"}),
                           plugin("shared", {}, false), plugin("ok"), plugin("dup"), plugin("dup"), old};
        PluginRegistry registry(entries, {"a", "b", "shared", "ok", "dup", "old"}, "", false);
        QCOMPARE(registry.activationOrder(), QStringList{"ok"});
    }
};

QTEST_GUILESS_MAIN(TestPluginRegistry)
#include "tst_pluginregistry.moc"
