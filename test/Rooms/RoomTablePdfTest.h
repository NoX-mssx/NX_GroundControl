#pragma once

#include "UnitTest.h"

/// The room table as a PDF: which rows a period holds, their order, and the file itself
class RoomTablePdfTest : public UnitTest
{
    Q_OBJECT

private slots:
    void _periodTest();
    void _htmlTest();
    void _writeTest();
};
