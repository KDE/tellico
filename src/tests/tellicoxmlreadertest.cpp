// SPDX-FileCopyrightText: 2026 The Tellico contributors
// SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL

#include "../translators/tellicoxmlreader.h"

#include <QTest>

class TellicoXmlReaderTest : public QObject {
Q_OBJECT

private Q_SLOTS:
  void testCompleteDocument();
  void testTruncatedDocument();
};

QTEST_GUILESS_MAIN(TellicoXmlReaderTest)

void TellicoXmlReaderTest::testCompleteDocument() {
  Tellico::Import::TellicoXmlReader reader{QUrl()};
  QVERIFY(reader.readNext(QByteArrayLiteral("<tellico syntaxVersion=\"11\"/>")));
  QVERIFY(reader.isComplete());
}

void TellicoXmlReaderTest::testTruncatedDocument() {
  Tellico::Import::TellicoXmlReader reader{QUrl()};
  QVERIFY(reader.readNext(QByteArrayLiteral("<tellico syntaxVersion=\"11\">")));
  QVERIFY(!reader.isComplete());
}

#include "tellicoxmlreadertest.moc"
