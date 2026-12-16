/***************************************************************************
    Copyright (C) 2015 Robby Stephenson <robby@periapsis.org>
 ***************************************************************************/

/***************************************************************************
 *                                                                         *
 *   This program is free software; you can redistribute it and/or         *
 *   modify it under the terms of the GNU General Public License as        *
 *   published by the Free Software Foundation; either version 2 of        *
 *   the License or (at your option) version 3 or any later version        *
 *   accepted by the membership of KDE e.V. (or its successor approved     *
 *   by the membership of KDE e.V.), which shall act as a proxy            *
 *   defined in Section 14 of version 3 of the license.                    *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program.  If not, see <http://www.gnu.org/licenses/>. *
 *                                                                         *
 ***************************************************************************/

#undef QT_NO_CAST_FROM_ASCII

#include "htmlexportertest.h"

#include "../translators/htmlexporter.h"
#include "../translators/tellicoimporter.h"
#include "../collections/bookcollection.h"
#include "../collections/videocollection.h"
#include "../collections/musiccollection.h"
#include "../collectionfactory.h"
#include "../entry.h"
#include "../document.h"
#include "../images/imagefactory.h"
#include "../models/entrygroupmodel.h"
#include "../models/modelmanager.h"
#include "../utils/datafileregistry.h"
#include "../utils/guiproxy.h"
#include "../config/tellico_config.h"
#include "../core/netaccess.h"

#include <KLocalizedString>

#include <QTest>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QFile>
#include <QStandardPaths>
#include <QProcess>
#include <QLoggingCategory>

#include <libxml/HTMLparser.h>
#include <libxslt/transform.h>
#include <libxslt/xsltutils.h>
#include <memory>

namespace {
// helper function to pass html through a validation stylesheet
QString validateHtml(const QString& html, const QString& stylesheetFile) {
  if(html.trimmed().isEmpty()) {
    return QStringLiteral("Empty HTML output");
  }

  const auto bytes = html.toUtf8();
  const std::unique_ptr<xmlDoc, decltype(&xmlFreeDoc)> doc(
      htmlReadMemory(bytes.constData(), bytes.size(), nullptr, "UTF-8",
                     HTML_PARSE_NONET | HTML_PARSE_NOERROR | HTML_PARSE_NOWARNING),
      xmlFreeDoc);
  if(!doc) {
    return QStringLiteral("Unable to parse HTML");
  }

  const auto path = QFile::encodeName(stylesheetFile);
  const std::unique_ptr<xsltStylesheet, decltype(&xsltFreeStylesheet)> stylesheet(
      xsltParseStylesheetFile(reinterpret_cast<const xmlChar*>(path.constData())),
      xsltFreeStylesheet);
  if(!stylesheet) {
    return QStringLiteral("Unable to load HTML validation stylesheet");
  }

  const std::unique_ptr<xmlDoc, decltype(&xmlFreeDoc)> result(
      xsltApplyStylesheet(stylesheet.get(), doc.get(), nullptr), xmlFreeDoc);
  if(!result) {
    return QStringLiteral("HTML validation transformation failed");
  }

  xmlChar* buffer = nullptr;
  int length = 0;
  const int status = xsltSaveResultToString(&buffer, &length, result.get(), stylesheet.get());
  const QString report = QString::fromUtf8(reinterpret_cast<const char*>(buffer), length);
  if(buffer) {
    xmlFree(buffer);
  }
  const QString prefix = QStringLiteral("HTML validation\n");
  if(status < 0 || !report.startsWith(prefix)) {
    return QStringLiteral("Unable to read HTML validation result");
  }
  return report.mid(prefix.size());
}

// generate html output from tellico file
QString templateHtml(const QString& xsltFile, const QString& tellicoFile) {
  Tellico::ImageFactory::clean(true);
  const QUrl url = QUrl::fromLocalFile(tellicoFile);
  Tellico::Import::TellicoImporter importer(url);
  const auto coll = importer.collection();
  if(!coll) {
    return QString();
  }
  Tellico::Export::HTMLExporter exporter(coll, url);
  exporter.setParseDOM(false); // shows error for <wbr> tags and is not necessary for check
  exporter.setEntries(coll->entries());
  exporter.setXSLTFile(xsltFile);
  exporter.setPrintGrouped(true);
  exporter.setOptions(exporter.options() | Tellico::Export::ExportComplete); // include loan info
  return exporter.text();
}

} // namespace

QTEST_GUILESS_MAIN( HtmlExporterTest )

void HtmlExporterTest::initTestCase() {
  QStandardPaths::setTestModeEnabled(true);
  KLocalizedString::setApplicationDomain("tellico");
  QLoggingCategory::setFilterRules(QStringLiteral("tellico.debug = true\ntellico.info = false"));
  Tellico::ImageFactory::init();
  Tellico::RegisterCollection<Tellico::Data::BookCollection> registerBook(Tellico::Data::Collection::Book, "book");
  Tellico::RegisterCollection<Tellico::Data::VideoCollection> registerVideo(Tellico::Data::Collection::Video, "video");
  Tellico::RegisterCollection<Tellico::Data::MusicCollection> registerMusic(Tellico::Data::Collection::Album, "album");
  Tellico::DataFileRegistry::self()->addDataLocation(QFINDTESTDATA("../../xslt/tellico2html.xsl"));
  Tellico::DataFileRegistry::self()->addDataLocation(QFINDTESTDATA("../../xslt/entry-templates/Fancy.xsl"));
  Tellico::DataFileRegistry::self()->addDataLocation(QFINDTESTDATA("../../xslt/report-templates/Column_View.xsl"));
}

void HtmlExporterTest::cleanupTestCase() {
  Tellico::ImageFactory::clean(true);
}

void HtmlExporterTest::testHtml() {
  Tellico::Config::setImageLocation(Tellico::Config::ImagesInLocalDir);
  // the default collection will use a temporary directory as a local image dir
  QVERIFY(!Tellico::ImageFactory::localDir().isEmpty());

  QString tempDirName;
  QTemporaryDir tempDir;
  QVERIFY(tempDir.isValid());
  tempDir.setAutoRemove(true);
  tempDirName = tempDir.path();
  QString fileName = tempDirName + "/with-image.tc";
  QString imageDirName = tempDirName + "/with-image_files/";

  // copy a collection file that includes an image into the temporary directory
  QVERIFY(QFile::copy(QFINDTESTDATA("data/with-image.tc"), fileName));

  Tellico::Data::Document* doc = Tellico::Data::Document::self();
  QVERIFY(doc->openDocument(QUrl::fromLocalFile(fileName)));
  QCOMPARE(Tellico::ImageFactory::localDir(), QUrl::fromLocalFile(imageDirName));
  // save the document, so the images get copied out of the .tc file into the local image directory
  QVERIFY(doc->saveDocument(QUrl::fromLocalFile(fileName)));

  auto groupModel = new Tellico::EntryGroupModel(this);
  Tellico::ModelManager::self()->setGroupModel(groupModel);

  Tellico::Data::CollPtr coll = doc->collection();
  QVERIFY(coll);

  Tellico::Export::HTMLExporter exp(coll, Tellico::Data::Document::self()->URL());
  exp.setEntries(coll->entries());
  exp.setExportEntryFiles(true);
  exp.setEntryXSLTFile(QStringLiteral("Fancy"));
  exp.setColumns({QStringLiteral("Title"),
                  QStringLiteral("Gift"),
                  QStringLiteral("Rating"),
                  QStringLiteral("Front Cover")});
  exp.setSortTitles({QStringLiteral("Title"),
                     QStringLiteral("Gift"),
                     QStringLiteral("Rating")});
  exp.setPrintGrouped(true);
  exp.setGroupBy({QStringLiteral("binding"),
                  QStringLiteral("author")});
  exp.setMaxImageSize(250, 250);
  exp.setURL(QUrl::fromLocalFile(tempDirName + "/testHtml.html"));

  QCOMPARE(exp.formatString(), QLatin1String("HTML"));
  QVERIFY(exp.fileFilter().contains(QLatin1String(";;All Files (*)")));

  const QString output = exp.text();
  QVERIFY(!output.isEmpty());

  // verify the relative location of the tellico2html.js file
  QVERIFY(output.contains(QStringLiteral("src=\"testHtml_files/tellico2html.js")));
  // verify relative location of image pics
  QVERIFY(output.contains(QStringLiteral("src=\"testHtml_files/pics/checkmark.png")));
  // verify relative location of entry link
  QVERIFY(output.contains(QStringLiteral("href=\"testHtml_files/Catching_Fire__The_Second_Book_of_the_Hunger_Games_-1.html")));
  // verify relative location of image file
  QVERIFY(output.contains(QStringLiteral("src=\"testHtml_files/17b54b2a742c6d342a75f122d615a793.jpeg")));
  // verify group heading
  QVERIFY(output.contains(QStringLiteral("<td class=\"groupName\" colspan=\"4\">Collins, Suzanne</td>")));
  // verify max image size
  QVERIFY(output.contains(QStringLiteral("height=\"250\"")));

  QVERIFY(exp.exec());
  QFile f(tempDirName + "/testHtml.html");
  QVERIFY(f.exists());
  QVERIFY(f.open(QIODevice::ReadOnly | QIODevice::Text));

  QTextStream in(&f);
  QString fileText = in.readAll();
  QVERIFY(fileText.contains(QStringLiteral("src=\"testHtml_files/tellico2html.js")));
  QVERIFY(fileText.contains(QStringLiteral("src=\"testHtml_files/pics/checkmark.png")));
  QVERIFY(fileText.contains(QStringLiteral("href=\"testHtml_files/Catching_Fire__The_Second_Book_of_the_Hunger_Games_-1.html")));
  QVERIFY(fileText.contains(QStringLiteral("src=\"testHtml_files/17b54b2a742c6d342a75f122d615a793.jpeg")));

  QVERIFY(QFile::exists(tempDirName + "/testHtml_files/tellico2html.js"));
  QVERIFY(QFile::exists(tempDirName + "/testHtml_files/pics/checkmark.png"));
  QVERIFY(QFile::exists(tempDirName + "/testHtml_files/17b54b2a742c6d342a75f122d615a793.jpeg"));

  // check entry html output
  QFile f2(tempDirName + "/testHtml_files/Catching_Fire__The_Second_Book_of_the_Hunger_Games_-1.html");
  QVERIFY(f2.exists());
  QVERIFY(f2.open(QIODevice::ReadOnly | QIODevice::Text));

  QTextStream in2(&f2);
  QString entryText = in2.readAll();
  // verify relative location of image file
  QVERIFY(entryText.contains(QStringLiteral("src=\"./17b54b2a742c6d342a75f122d615a793.jpeg")));
  // verify relative location of image pics
  QVERIFY(entryText.contains(QStringLiteral("src=\"pics/checkmark.png")));
  // verify link to parent html file
  QVERIFY(entryText.contains(QStringLiteral("href=\"../testHtml.html")));

  // sanity check, the directory should not exists after QTemporaryDir destruction
  tempDir.remove();
  QVERIFY(!QDir(tempDirName).exists());
}

void HtmlExporterTest::testHtmlTitle() {
  // no default fields
  Tellico::Data::CollPtr coll(new Tellico::Data::BookCollection(false));
  coll->setTitle(QStringLiteral("Robby's Books"));

  Tellico::Data::FieldPtr f(new Tellico::Data::Field(QStringLiteral("not-title"),
                                                     QStringLiteral("Not Title")));
  coll->addField(f);

  Tellico::Data::EntryPtr e(new Tellico::Data::Entry(coll));
  e->setField(f->name(), QStringLiteral("title"));
  coll->addEntries(e);

  Tellico::Export::HTMLExporter exporter(coll, QUrl());
  exporter.setEntries(coll->entries());
  exporter.setColumns( {f->title()} );
  exporter.setExportEntryFiles(true);

  const QString output = exporter.text();
  QVERIFY(!output.isEmpty());

  // check https://bugs.kde.org/show_bug.cgi?id=348381
  static const QRegularExpression rx(QStringLiteral("<title>.*</title>"));
  auto match = rx.match(output);
  QVERIFY(match.hasMatch());
  QCOMPARE(match.captured(), QStringLiteral("<title>Robby's Books</title>"));

  // verify link exists for a collection with no title
  QVERIFY(output.contains(QStringLiteral("href=\"_files/title-1.html\"")));
}

void HtmlExporterTest::testHtmlSorting() {
  Tellico::Data::CollPtr coll(new Tellico::Data::BookCollection(true));
  Tellico::Data::EntryPtr e1(new Tellico::Data::Entry(coll));
  Tellico::Data::EntryPtr e2(new Tellico::Data::Entry(coll));
  Tellico::Data::EntryPtr e3(new Tellico::Data::Entry(coll));
  Tellico::Data::EntryPtr e4(new Tellico::Data::Entry(coll));
  Tellico::Data::EntryPtr e5(new Tellico::Data::Entry(coll));
  Tellico::Data::EntryPtr e6(new Tellico::Data::Entry(coll));
  e1->setField(QStringLiteral("title"), QStringLiteral("title1"));
  e2->setField(QStringLiteral("title"), QStringLiteral("title10"));
  e3->setField(QStringLiteral("title"), QStringLiteral("title2"));
  e4->setField(QStringLiteral("title"), QStringLiteral("title2"));
  e5->setField(QStringLiteral("title"), QStringLiteral("title20"));
  e6->setField(QStringLiteral("title"), QStringLiteral("title3"));
  e3->setField(QStringLiteral("author"), QStringLiteral("aaa10"));
  e4->setField(QStringLiteral("author"), QStringLiteral("aaa2"));
  e5->setField(QStringLiteral("author"), QStringLiteral("aaa2"));
  e6->setField(QStringLiteral("author"), QStringLiteral("aaa2"));
  coll->addEntries({e1, e2, e3, e6, e5, e4});

  auto groupModel = new Tellico::EntryGroupModel(this);
  Tellico::ModelManager::self()->setGroupModel(groupModel);

  Tellico::Export::HTMLExporter exporter(coll, QUrl());
  exporter.setEntries(coll->entries());
  exporter.setColumns({QStringLiteral("Title"), QStringLiteral("Author")});
  exporter.setSortTitles({QStringLiteral("Title"), QStringLiteral("Author")});

  const auto output = exporter.text();
  QVERIFY(!output.isEmpty());

  auto idx = output.indexOf(QStringLiteral("title1<"));
  QVERIFY(idx > -1);
  idx = output.indexOf(QStringLiteral("title2<"), idx);
  QVERIFY(idx > -1);
  // 10 is after 2
  idx = output.indexOf(QStringLiteral("title10<"), idx);
  QVERIFY(idx > -1);

  idx = output.indexOf(QStringLiteral("aaa2"));
  QVERIFY(idx > -1);
  // e3 comes after e4 by author
  idx = output.indexOf(QStringLiteral("aaa10"), idx);
  QVERIFY(idx > -1);

  exporter.setPrintHeaders(true);
  exporter.setPrintGrouped(true);
  exporter.setGroupBy({ QStringLiteral("author") });

  const auto output2 = exporter.text();
  QVERIFY(!output2.isEmpty());
  QVERIFY(output != output2);

  idx = output2.indexOf(QStringLiteral("title2<"));
  QVERIFY(idx > -1);
  idx = output2.indexOf(QStringLiteral("title3<"), idx);
  QVERIFY(idx > -1);
  // 20 is after 3
  idx = output2.indexOf(QStringLiteral("title20<"), idx);
  QVERIFY(idx > -1);
}

void HtmlExporterTest::testReportHtml() {
  Tellico::Data::CollPtr coll(new Tellico::Data::BookCollection(true));
  coll->setTitle(QStringLiteral("Robby's Books"));

  Tellico::Data::EntryPtr e(new Tellico::Data::Entry(coll));
  e->setField(QStringLiteral("title"), QStringLiteral("My Title"));
  e->setField(QStringLiteral("rating"), QStringLiteral("3"));
  coll->addEntries(e);

  Tellico::Export::HTMLExporter exporter(coll, QUrl());
  exporter.setXSLTFile(QFINDTESTDATA("../../xslt/report-templates/Column_View.xsl"));
  exporter.setEntries(coll->entries());

  QString output = exporter.text();
  QVERIFY(!output.isEmpty());

  // check that cdate is passed correctly
  static const QRegularExpression rx(QStringLiteral("div class=\"box header-right\"><span>(.*)</span"));
  QRegularExpressionMatch match = rx.match(output);
  QVERIFY(match.hasMatch());
  QCOMPARE(match.captured(1), QLocale().toString(QDate::currentDate()));

  // test image location in tmp directory
  Tellico::Export::HTMLExporter exporter2(coll, QUrl());
  exporter2.setXSLTFile(QFINDTESTDATA("../../xslt/report-templates/Image_List.xsl"));
  exporter2.setEntries(coll->entries());
  exporter2.setColumns(QStringList() << QStringLiteral("Title") << QStringLiteral("Rating"));

  QString output2 = exporter2.text();
  QVERIFY(!output2.isEmpty());
  QRegularExpression starsPathRx(QStringLiteral("src=\"(.+stars3.png)\""));
  auto starsMatch = starsPathRx.match(output2);
  QVERIFY(starsMatch.hasMatch());
  // the rating pic image should be an absolute local path
  // but that's only when Tellico is fully installed
  QString installPath = QStandardPaths::locate(QStandardPaths::GenericDataLocation, QStringLiteral("tellico/pics/stars3.png"));
  if(!installPath.isEmpty()) {
    QFileInfo starsInfo(starsMatch.captured(1));
    QVERIFY(starsInfo.isAbsolute());
  }
}

void HtmlExporterTest::testDirectoryNames() {
  Tellico::Data::CollPtr coll(new Tellico::Data::BookCollection(true));
  Tellico::Export::HTMLExporter exp(coll, QUrl());

  exp.setURL(QUrl::fromLocalFile(QDir::homePath() + QStringLiteral("/test.html")));
  QCOMPARE(exp.fileDir(), QUrl::fromLocalFile(QDir::homePath() + QStringLiteral("/test_files/")));
  QCOMPARE(exp.fileDirName(), QStringLiteral("test_files/"));

  // setCollectionUrl used when exporting entry files only
  exp.setCollectionURL(QUrl::fromLocalFile(QDir::homePath()));
  QCOMPARE(exp.fileDirName(), QStringLiteral("/"));
}

void HtmlExporterTest::testTemplatesTidy() {
  const QString tidy = QStandardPaths::findExecutable(QStringLiteral("tidy"));
  if(tidy.isEmpty()) {
    QSKIP("This test requires tidy", SkipAll);
  }

  QFETCH(QString, xsltFile);
  QFETCH(QString, tellicoFile);

  QStringList tidyArgs = { QStringLiteral("-errors"),
                           QStringLiteral("-quiet"),
                           QStringLiteral("--show-warnings"),
                           QStringLiteral("no"),
                           QStringLiteral("--strict-tags-attributes"),
                           QStringLiteral("yes") };
  QProcessEnvironment tidyEnv;
  // suppress warning about no tidyrc file
  tidyEnv.insert(QStringLiteral("HTML_TIDY"), QStringLiteral("/dev/null"));

  const QString output = templateHtml(xsltFile, tellicoFile);
  QVERIFY(!output.isEmpty());
  QVERIFY(!output.contains(QStringLiteral("<p><p>")));
  QProcess tidyProc;
  tidyProc.setProcessEnvironment(tidyEnv);
  tidyProc.setProcessChannelMode(QProcess::SeparateChannels);
  tidyProc.setReadChannel(QProcess::StandardError);
  tidyProc.start(tidy, tidyArgs);
  QVERIFY(tidyProc.waitForStarted());

  tidyProc.write(output.toUtf8() + '\n');
  QVERIFY(tidyProc.waitForBytesWritten());
  tidyProc.closeWriteChannel();
  QVERIFY(tidyProc.waitForFinished());

  QTextStream ts(&tidyProc);
  QString errorOutput = ts.readLine();
  while(!errorOutput.isEmpty()) {
    qDebug() << errorOutput;
    errorOutput = ts.readLine();
  }

  tidyProc.close();
  QCOMPARE(tidyProc.exitStatus(), QProcess::NormalExit);
  // tidy exit codes are 0 for none, 1 for warnings only, 2 for errors
  QVERIFY(tidyProc.exitCode() < 2);
}

void HtmlExporterTest::testTemplatesTidy_data() {
  QTest::addColumn<QString>("xsltFile");
  QTest::addColumn<QString>("tellicoFile");

  const auto ted = QFINDTESTDATA(QStringLiteral("data/ted_lasso.xml"));
  const auto moody = QFINDTESTDATA(QStringLiteral("data/moody_blue.xml"));

  QDir entryDir(QFINDTESTDATA(QStringLiteral("../../xslt/entry-templates/Default.xsl")));
  entryDir.cdUp();
  foreach(const QString& file, entryDir.entryList({"*.xsl"}, QDir::Files)) {
    const QString test1 = file + QLatin1String(":ted");
    const QString test2 = file + QLatin1String(":moody");
    QTest::newRow(test1.toUtf8().constData()) << file << ted;
    QTest::newRow(test2.toUtf8().constData()) << file << moody;
  }
  QDir reportDir(QFINDTESTDATA(QStringLiteral("../../xslt/report-templates/Column_View.xsl")));
  reportDir.cdUp();
  foreach(const QString& file, reportDir.entryList({"*.xsl"}, QDir::Files)) {
    const QString test1 = file + QLatin1String(":ted");
    const QString test2 = file + QLatin1String(":moody");
    QTest::newRow(test1.toUtf8().constData()) << file << ted;
    QTest::newRow(test2.toUtf8().constData()) << file << moody;
  }
  QDir xsltDir(QFINDTESTDATA(QStringLiteral("../../xslt/tellico2html.xsl")));
  xsltDir.cdUp();
  foreach(const QString& file, xsltDir.entryList({"tellico*.xsl"}, QDir::Files)) {
    // only want selected of these templates
    if(file.contains(QLatin1String("tellico2gcstar")) ||
       file.contains(QLatin1String("tellico2onix")) ||
       file.contains(QLatin1String("tellico-common"))) continue;
    const QString test1 = file + QLatin1String(":ted");
    const QString test2 = file + QLatin1String(":moody");
    QTest::newRow(test1.toUtf8().constData()) << file << ted;
    QTest::newRow(test2.toUtf8().constData()) << file << moody;
  }
}

void HtmlExporterTest::testTemplatesSemantic() {
  QFETCH(QString, xsltFile);
  QFETCH(QString, tellicoFile);
  const QString stylesheet = QFINDTESTDATA("html-validation.xsl");
  QVERIFY(!stylesheet.isEmpty());
  const QString output = templateHtml(xsltFile, tellicoFile);
  QVERIFY(!output.isEmpty());
  const QString errors = validateHtml(output, stylesheet);
  QVERIFY2(errors.isEmpty(), qPrintable(errors));
}

void HtmlExporterTest::testTemplatesSemantic_data() {
  // same test files as tidy uses, but separate test in case tidy isn't available
  testTemplatesTidy_data();
}

// test the validation spreadsheet itself
void HtmlExporterTest::testHtmlValidation() {
  QFETCH(QString, html);
  QFETCH(QString, expected);
  const QString stylesheet = QFINDTESTDATA("html-validation.xsl");
  QVERIFY(!stylesheet.isEmpty());
  const QString errors = validateHtml(html, stylesheet);
  if(expected.isEmpty()) {
    QVERIFY2(errors.isEmpty(), qPrintable(errors));
  } else {
    QVERIFY2(errors.contains(expected), qPrintable(errors));
  }
}

void HtmlExporterTest::testHtmlValidation_data() {
  QTest::addColumn<QString>("html");
  QTest::addColumn<QString>("expected");
  const auto add = [](const char* name, const char* html, const char* expected = "") {
    QTest::newRow(name) << QString::fromUtf8(html) << QString::fromUtf8(expected);
  };
  add("valid", "<p>Text</p>");
  add("table-width", "<table><tr><th>A</th></tr><tr><td>B</td><td>C</td></tr></table>", "Inconsistent table width");
  add("colspan", "<table><thead><tr><th colspan='2'>A</th></tr></thead><tbody><tr><td>B</td><td>C</td></tr></tbody></table>");
  add("rowspan", "<table><tr><td rowspan='2'>A</td><td>B</td></tr><tr><td>C</td></tr></table>");
  add("bad-span", "<table><tr><td colspan='0'>A</td></tr></table>", "Invalid colspan");
  add("empty-row", "<table><tr></tr></table>", "Empty table row");
  add("nested-table", "<table><tr><td><table><tr><td>A</td></tr><tr><td>B</td><td>C</td></tr></table></td></tr></table>", "Inconsistent table width");
  add("duplicate-id", "<p id='a'>A</p><p id='a'>B</p>", "Duplicate ID");
  add("invalid-id", "<p id='a b'>A</p>", "Invalid ID");
  add("missing-alt", "<img src='a.png'>", "Image without alt");
  add("missing-src", "<img alt=''>", "Image without source");
  add("decorative-image", "<img src='a.png' alt=''>");
  add("broken-anchor", "<a href='#missing'>A</a>", "Unresolved anchor");
  add("legacy-anchor", "<a name='old'></a><a href='#old'>A</a>");
  add("invalid-list", "<ul><div>A</div></ul>", "Invalid list child");
  add("image-zero", "<img src='a' alt='' width='0'>", "Invalid image width");
  add("image-percent", "<img src='a' alt='' width='100%'>");
  add("image-link", "<a href=''><img src='a' alt=''></a>", "Empty image hyperlink");
  add("css-equals", "<p class='category' style='width=100%'>A</p>", "Malformed inline CSS");
  add("css-empty", "<p style='color:'>A</p>", "Malformed inline CSS");
  add("css-nan", "<p style='width:NaN%'>A</p>", "NaN in inline CSS");
  add("css-alignment", "<p style='align-items: top'>A</p>", "Invalid CSS alignment");
  add("css-valid", "<p style='width:100%; color:red;'>A</p>");
  add("css-complex", "<p style='background:url(data:image/png;base64,a)'>A</p>");
  add("numeric-nan", "<table width='NaN'><tr><td>A</td></tr></table>", "NaN in numeric attribute");
  add("orphan-cell", "<div><td>A</td></div>", "Orphaned table element");
  add("orphan-row", "<div><tr><td>A</td></tr></div>", "Orphaned table element");
  add("headers-valid", "<table><tr><th id='a'>A</th><th id='b'>B</th></tr><tr><td headers='a b' colspan='2'>C</td></tr></table>");
  add("headers-missing", "<table><tr><td headers='missing'>A</td></tr></table>", "Unresolved table header");
  add("headers-other-table", "<table><tr><th id='a'>A</th></tr></table><table><tr><td headers='a'>B</td></tr></table>", "Unresolved table header");
  add("i18n", "<i18n>A</i18n>", "Unprocessed markup");
  add("tc", "<tc:entry>A</tc:entry>", "Unprocessed markup");
  add("xsl", "<xsl:value-of select=\"a\"/>", "Unprocessed markup");
}

void HtmlExporterTest::testEntryTemplates() {
  QFETCH(QString, xsltFile);
  QFETCH(QString, collFile);

  Tellico::ImageFactory::clean(true);

  const QUrl url = QUrl::fromLocalFile(collFile);
  Tellico::Import::TellicoImporter importer(url);
  Tellico::Data::CollPtr coll = importer.collection();
  QVERIFY(coll);

  Tellico::Export::HTMLExporter exporter(coll, url);
  exporter.setParseDOM(false); // shows error for <wbr> tags and is not necessary for check
  exporter.setEntries(coll->entries());
  exporter.setXSLTFile(xsltFile);
  exporter.setPrintGrouped(true);
  long opt = exporter.options();
  opt |= Tellico::Export::ExportComplete; // include loan info
  exporter.setOptions(opt);

  // check that the loan info appears in all generated HTML
  const QString output = exporter.text();
  QVERIFY(output.contains(QStringLiteral("Robby")));
  QVERIFY(!output.contains(QStringLiteral("Disc 2"))); // make sure the empty Disc 2 track table is not shown
}

void HtmlExporterTest::testEntryTemplates_data() {
  QTest::addColumn<QString>("xsltFile");
  QTest::addColumn<QString>("collFile");

  QDir entryDir(QFINDTESTDATA(QStringLiteral("../../xslt/entry-templates/Default.xsl")));
  entryDir.cdUp();
  foreach(const QString& file, entryDir.entryList({"*.xsl"}, QDir::Files)) {
    // skip non-book templates for the book collection
    if(!file.contains(QStringLiteral("Album")) &&
       !file.contains(QStringLiteral("Video"))) {
      QTest::addRow("%s %s", qPrintable(file), "books") << file << QFINDTESTDATA(QStringLiteral("data/books-format11.bc"));
    }
    // skip video file for the album collection
    if(!file.contains(QStringLiteral("Video"))) {
      QTest::addRow("%s %s", qPrintable(file), "music") << file << QFINDTESTDATA(QStringLiteral("data/album-multi-disc.tc"));
    }
    if(!file.contains(QStringLiteral("Album"))) {
      QTest::addRow("%s %s", qPrintable(file), "video") << file << QFINDTESTDATA(QStringLiteral("data/movies-many.tc"));
    }
  }
}

void HtmlExporterTest::testPrinting() {
  auto groupModel = new Tellico::EntryGroupModel(this);
  Tellico::ModelManager::self()->setGroupModel(groupModel);

  Tellico::Config::setImageLocation(Tellico::Config::ImagesInFile);
  QUrl url = QUrl::fromLocalFile(QFINDTESTDATA(QStringLiteral("data/with-image.tc")));
  Tellico::Import::TellicoImporter importer(url);
  Tellico::Data::CollPtr coll = importer.collection();
  QVERIFY(coll);

  // mimic PrintHandler::generateHtml()
  Tellico::Export::HTMLExporter exporter(coll, url);
  exporter.setEntries(coll->entries());
  exporter.setXSLTFile(QFINDTESTDATA(QStringLiteral("../../xslt/tellico-printing.xsl")));
  exporter.setPrintHeaders(true);
  exporter.setPrintGrouped(true);
  exporter.setGroupBy({ QStringLiteral("author") });
  exporter.setColumns({ QStringLiteral("Title"),
                        QStringLiteral("Gift"),
                        QStringLiteral("Rating"),
                        QStringLiteral("Front Cover")});
  exporter.setMaxImageSize(100, 100);
  exporter.setOptions(Tellico::Export::ExportUTF8 | Tellico::Export::ExportFormatted);

  const QString output = exporter.text();
  QVERIFY(!output.isEmpty());

  // verify relative location of image pics
  QVERIFY(output.contains(QStringLiteral("pics/checkmark.png")));
  // verify relative location of image file
  QVERIFY(output.contains(QStringLiteral("/17b54b2a742c6d342a75f122d615a793.jpeg")));
  // verify max image size
  QVERIFY(output.contains(QStringLiteral("height=\"100\"")));
}

// https://bugs.kde.org/show_bug.cgi?id=522094
void HtmlExporterTest::testLinkedImage() {
  QUrl imgUrl = QUrl::fromLocalFile(QFINDTESTDATA("../../icons/tellico.png"));
  imgUrl = imgUrl.adjusted(QUrl::NormalizePathSegments);

  // use a linkOnly image
  // addImage(url, quiet, referer, link)
  const QString imgId = Tellico::ImageFactory::addImage(imgUrl, false, QUrl(), true);
  QCOMPARE(imgId, imgUrl.url());

  Tellico::Data::CollPtr coll(new Tellico::Data::BookCollection(true));
  coll->setTitle(QStringLiteral("Robby's Books"));

  Tellico::Data::EntryPtr e(new Tellico::Data::Entry(coll));
  e->setField(QStringLiteral("title"), QStringLiteral("My Title"));
  e->setField(QStringLiteral("cover"), imgId);
  e->setField(QStringLiteral("rating"), QStringLiteral("3"));
  coll->addEntries(e);

  QTemporaryDir tempDir;
  QVERIFY(tempDir.isValid());
  tempDir.setAutoRemove(true);

  Tellico::Export::HTMLExporter exporter(coll, QUrl());
  exporter.setXSLTFile(QFINDTESTDATA("../../xslt/tellico2html.xsl"));
  exporter.setEntries(coll->entries());
  exporter.setExportEntryFiles(true);
  exporter.setEntryXSLTFile(QStringLiteral("Fancy"));
  exporter.setURL(QUrl::fromLocalFile(tempDir.path() + "/testHtml.html"));

  const QString output = exporter.text();
  QVERIFY(!output.isEmpty());
  QVERIFY2(Tellico::NetAccess::lastErrorString().isEmpty(),
           "Last error message is not empty after generating output");
  QVERIFY2(Tellico::GUI::Proxy::lastSorry().isEmpty(),
           "Last sorry message is not empty after generating output");
  QVERIFY(output.contains(QStringLiteral("testHtml_files/My_Title-1.html\"")));
  QVERIFY(exporter.exec());

  QFile f(tempDir.path() + "/testHtml_files/My_Title-1.html");
  QVERIFY(f.exists());
  QVERIFY(f.open(QIODevice::ReadOnly | QIODevice::Text));

  QTextStream in(&f);
  const QString fileText = in.readAll();
  QVERIFY(fileText.contains(QStringLiteral("src=\"") + imgId));

  QVERIFY2(Tellico::NetAccess::lastErrorString().isEmpty(),
           "Last error message is not empty after writing output");
  QVERIFY2(Tellico::GUI::Proxy::lastSorry().isEmpty(),
           "Last sorry message is not empty after writing output");
}

// https://bugs.kde.org/show_bug.cgi?id=523140
void HtmlExporterTest::testNoFields() {
  // no fields at all
  Tellico::Data::CollPtr coll(new Tellico::Data::Collection(false));
  Tellico::Data::EntryPtr e(new Tellico::Data::Entry(coll));
  coll->addEntries(e);

  QTemporaryDir tempDir;
  QVERIFY(tempDir.isValid());
  tempDir.setAutoRemove(true);

  Tellico::Export::HTMLExporter exporter(coll, QUrl());
  exporter.setURL(QUrl::fromLocalFile(tempDir.path() + "/testHtml.html"));
  exporter.setXSLTFile(QFINDTESTDATA("../../xslt/tellico2html.xsl"));
  exporter.setParseDOM(true); // required since HtmlExporter only creates individual entry files if parsing DOM
  exporter.setEntries(coll->entries());
  exporter.setExportEntryFiles(true);
  exporter.setEntryXSLTFile(QStringLiteral("Fancy"));

  QVERIFY(exporter.exec());
  QVERIFY(QFile::exists(tempDir.path() + "/testHtml_files/entry-1.html"));
}

// https://bugs.kde.org/show_bug.cgi?id=523140
void HtmlExporterTest::testNoTitle() {
  // no explicit title field
  Tellico::Data::CollPtr coll(new Tellico::Data::Collection(false));
  Tellico::Data::FieldPtr f(new Tellico::Data::Field(QStringLiteral("name"), QStringLiteral("Name")));
  coll->addField(f);

  Tellico::Data::EntryPtr e(new Tellico::Data::Entry(coll));
  e->setField(f->name(), QStringLiteral("test"));
  coll->addEntries(e);

  QTemporaryDir tempDir;
  QVERIFY(tempDir.isValid());
  tempDir.setAutoRemove(false);

  Tellico::Export::HTMLExporter exporter(coll, QUrl());
  exporter.setURL(QUrl::fromLocalFile(tempDir.path() + "/testHtml.html"));
  exporter.setXSLTFile(QFINDTESTDATA("../../xslt/tellico2html.xsl"));
  exporter.setParseDOM(true); // required since HtmlExporter only creates individual entry files if parsing DOM
  exporter.setEntries(coll->entries());
  exporter.setExportEntryFiles(true);
  exporter.setEntryXSLTFile(QStringLiteral("Fancy"));

  QVERIFY(exporter.exec());
  QVERIFY(QFile::exists(tempDir.path() + "/testHtml_files/test-1.html"));
}
