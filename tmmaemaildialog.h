#ifndef TMMAEMAILDIALOG_H
#define TMMAEMAILDIALOG_H

#include <QDialog>
#include <QString>

class QLabel;
class QPushButton;
class TMFLEREmailFileListWidget;

class TMMAEmailDialog : public QDialog
{
    Q_OBJECT

public:
    explicit TMMAEmailDialog(const QString& mergedFilePath,
                             const QString& networkPrintFilePath,
                             QWidget* parent = nullptr);

private:
    QLabel* m_headingLabel;
    TMFLEREmailFileListWidget* m_fileList;
    QLabel* m_helpLabel;
    QPushButton* m_closeButton;
};

#endif // TMMAEMAILDIALOG_H
