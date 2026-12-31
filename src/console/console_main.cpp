#include <QApplication>
#include <QCommandLineParser>

#include "main_window.h"

int main(int argc, char **argv) {
  QApplication app(argc, argv);
  app.setApplicationName("EdgeGuardConsole");

  QCommandLineParser parser;
  parser.addHelpOption();
  QCommandLineOption host_opt("host", "EdgeGuard server IP", "host", "127.0.0.1");
  QCommandLineOption port_opt("port", "EdgeGuard server port", "port", "20090");
  QCommandLineOption db_opt("db", "Center SQLite3 event DB path", "db", "/tmp/edgeguard_events.db");
  QCommandLineOption auto_opt("autotest-sec", "Run scripted verification for N seconds", "sec", "0");
  QCommandLineOption shot_opt("screenshot", "Save live GUI screenshot PNG", "path", "");
  parser.addOptions({host_opt, port_opt, db_opt, auto_opt, shot_opt});
  parser.process(app);

  edgeguard::MainWindow win(parser.value(host_opt), parser.value(port_opt).toUShort(), parser.value(db_opt));
  win.show();

  int auto_sec = parser.value(auto_opt).toInt();
  if (auto_sec > 0) {
    win.startAutoVerification(auto_sec, parser.value(shot_opt));
  }
  return app.exec();
}
