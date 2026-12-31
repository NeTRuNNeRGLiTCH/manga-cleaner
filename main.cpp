#include "axis_cleaner.h"
#include <QtWidgets/QApplication>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include "src/core/state/session_data.h"

int main(int argc, char* argv[])
{
    const QString legacy_state_dir =
        QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/working_state";

    QCoreApplication::setOrganizationName("AxisStudio");
    QCoreApplication::setApplicationName("AxisStudio");

    QApplication app(argc, argv);

    const QString state_dir = session_data::working_state_dir();
    if (state_dir != legacy_state_dir
        && QDir(legacy_state_dir).exists()
        && !QFileInfo::exists(state_dir)) {
        QDir().mkpath(QFileInfo(state_dir).absolutePath());
        if (QDir().rename(legacy_state_dir, state_dir)) {
            QDir(QFileInfo(legacy_state_dir).absolutePath())
                .rmdir(QFileInfo(legacy_state_dir).fileName());
        }
    }

    axis_cleaner window;

    // Optional CLI runtime overrides: --backend trt|openvino --ov-device gpu|igpu|cpu --inpaint auto|fast|heavy
    const QStringList args = QCoreApplication::arguments();
    {
        QString cli_backend;
        QString cli_ov_device;
        const int be_idx = args.indexOf("--backend");
        if (be_idx >= 0 && be_idx + 1 < args.size()) {
            cli_backend = args.at(be_idx + 1).trimmed().toLower();
        }
        const int ov_idx = args.indexOf("--ov-device");
        if (ov_idx >= 0 && ov_idx + 1 < args.size()) {
            cli_ov_device = args.at(ov_idx + 1).trimmed().toLower();
        }
        if (!cli_backend.isEmpty() || !cli_ov_device.isEmpty()) {
            window.apply_cli_backend_override(cli_backend, cli_ov_device);
        }
    }

    InpaintEngine cli_inpaint_mode = InpaintEngine::Auto;
    {
        const int inp_idx = args.indexOf("--inpaint");
        if (inp_idx >= 0 && inp_idx + 1 < args.size()) {
            const QString m = args.at(inp_idx + 1).trimmed().toLower();
            if (m == QLatin1String("fast") || m == QLatin1String("lama")) {
                cli_inpaint_mode = InpaintEngine::Fast;
            }
            else if (m == QLatin1String("heavy") || m == QLatin1String("moebius")) {
                cli_inpaint_mode = InpaintEngine::Heavy;
            }
        }
    }

    // Optional visual-verification CLI hook: axis_cleaner.exe --ui-snapshot <dir> [--showcase-dir <dir>]
    const int snap_idx = args.indexOf("--ui-snapshot");
    if (snap_idx >= 0 && snap_idx + 1 < args.size()) {
        QString showcase_dir;
        const int sc_idx = args.indexOf("--showcase-dir");
        if (sc_idx >= 0 && sc_idx + 1 < args.size()) {
            showcase_dir = args.at(sc_idx + 1);
        }
        return window.capture_ui_showcase(args.at(snap_idx + 1), showcase_dir);
    }

    // Optional live Hugging Face downloader verification hook:
    //   axis_cleaner.exe --test-hf-download <sm_folder|openvino> <dest_dir>
    const int hf_idx = args.indexOf("--test-hf-download");
    if (hf_idx >= 0 && hf_idx + 2 < args.size()) {
        return window.run_hf_download_test(args.at(hf_idx + 1), args.at(hf_idx + 2));
    }

    // Optional live end-to-end verification hook:
    //   axis_cleaner.exe --e2e-test <input_image> <output_dir> [--backend trt|openvino] [--ov-device gpu|igpu|cpu] [--inpaint auto|fast|heavy]
    const int e2e_idx = args.indexOf("--e2e-test");
    if (e2e_idx >= 0 && e2e_idx + 2 < args.size()) {
        return window.run_e2e_verification(args.at(e2e_idx + 1), args.at(e2e_idx + 2), cli_inpaint_mode);
    }

    // Optional full-chapter staged benchmark & verification hook:
    //   axis_cleaner.exe --chapter-test <chapter_dir> <output_dir> [--sfx-off] [--lang ar|en|es] [--translate|--no-translate] [--backend trt|openvino] [--ov-device gpu|igpu|cpu] [--inpaint auto|fast|heavy]
    const int chap_idx = args.indexOf("--chapter-test");
    if (chap_idx >= 0 && chap_idx + 2 < args.size()) {
        const QString chapter_dir = args.at(chap_idx + 1);
        const QString output_dir  = args.at(chap_idx + 2);
        const bool include_sfx = !args.contains("--sfx-off");
        QString lang = QStringLiteral("en");
        const int lang_idx = args.indexOf("--lang");
        if (lang_idx >= 0 && lang_idx + 1 < args.size()) {
            lang = args.at(lang_idx + 1).trimmed().toLower();
        }
        bool use_translate = true;
        if (args.contains("--no-translate")) use_translate = false;
        if (args.contains("--translate"))    use_translate = true;
        return window.run_chapter_verification(
            chapter_dir, output_dir, include_sfx, lang, use_translate, cli_inpaint_mode);
    }

    window.show();
    window.schedule_startup_checks();
    return app.exec();
}
