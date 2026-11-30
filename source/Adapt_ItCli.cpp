// See license/LICENSING.txt for the Adapt It license terms.

#include <cstring>
#include <iostream>
#include <string>
#include <sys/stat.h>

#include <wx/wx.h>
#include <wx/docview.h>
#include <wx/file.h>
#include <wx/filename.h>
#include <wx/xml/xml.h>

#include "Adapt_It.h"
#include "Adapt_ItDoc.h"
#include "Adapt_ItView.h"
#include "ExportFunctions.h"
#include "helpers.h"
#include "XML.h"

extern CAdapt_ItApp* gpApp;

namespace
{
wxAppConsole* CreateConsoleApp()
{
    return new wxAppConsole;
}

enum class Format { Usfm, Xml };

bool LoadUsfm(CAdapt_ItApp& app, CAdapt_ItDoc& doc, const wxString& path,
              SPList& phrases, wxString& error)
{
    wxString input;
    wxString* buffer = &input;
    if (!wxFileName::FileExists(path) ||
        GetNewFile(buffer, app.m_nInputFileLength, path) != getNewFile_success)
        error = wxString::Format(wxT("could not read source USFM: %s"), path.c_str());
    else
    {
        doc.PrepareSourceTextForImport(buffer, false);
        if (input.empty() || doc.IsUnstructuredPlainText(input))
            error = wxT("input must contain structured USFM");
        else if (doc.TokenizeText(0, &phrases, input, app.m_nInputFileLength) > 0 && !phrases.IsEmpty())
            return true;
        else
            error = wxT("could not tokenize source USFM");
    }
    return false;
}

bool LoadXml(CAdapt_ItDoc& doc, wxString path, SPList& phrases, wxString& error)
{
    // The legacy reader also restores settings and has migration paths. Check
    // the input before invoking it: the CLI supports only native current XML.
    wxXmlDocument xml;
    if (wxFileName::FileExists(path) && xml.Load(path) && xml.IsOk() &&
        xml.GetRoot()->GetName() == wxT("AdaptItDoc") &&
        (xml.GetFileEncoding().empty() || xml.GetFileEncoding().CmpNoCase(wxT("UTF-8")) == 0))
    {
        const wxXmlNode* settings = xml.GetRoot()->GetChildren();
        while (settings && settings->GetType() != wxXML_ELEMENT_NODE)
            settings = settings->GetNext();
        if (settings && settings->GetName() == wxT("Settings") &&
            settings->GetAttribute(wxT("docVersion")) == wxString::Format(wxT("%d"), VERSION_NUMBER))
        {
            if (ReadDoc_XML(path, &doc, wxEmptyString, 0) && !phrases.IsEmpty())
                return true;
            error = wxT("could not read source phrases from the Adapt It XML document");
            return false;
        }
    }
    error = wxString::Format(wxT("expected a native Adapt It XML document (version %d): %s"),
                             VERSION_NUMBER, path.c_str());
    return false;
}

// One command, one document: keep desktop globals in scope only for loading
// and the operation that consumes the loaded document.
template<typename Operation>
bool WithDocument(CAdapt_ItApp& app, CAdapt_ItDoc& doc, const wxString& path, Format from,
                  wxString& error, const Operation& operation)
{
    app.InitializeParserMarkers();
    wxDocManager manager;
    app.m_pDocManager = &manager;
    MapSfmToUSFMAnalysisStruct usfmStyles, pngStyles, combinedStyles;
    wxArrayPtrVoid styles;
    app.m_pUsfmStylesMap = &usfmStyles;
    app.m_pPngStylesMap = &pngStyles;
    app.m_pUsfmAndPngStylesMap = &combinedStyles;
    app.m_pMappedObjectPointers = &styles;
    app.gCurrentSfmSet = UsfmOnly;
    SetupDefaultStylesMap();
    app.SetupMarkerStrings();
    app.InitializePunctuation();
    app.m_strSpacelessSourcePuncts = MakeSpacelessPunctsString(&app, sourceLang);
    app.m_precSrcPuncts = app.MakeSourcePrecPuncts(app.m_strSpacelessSourcePuncts);
    app.m_finalSrcPuncts = app.MakeSourceFinalPuncts(app.m_strSpacelessSourcePuncts);

    // wxDocManager resolves the current document through its active view.
    // Register a view without calling OnCreate() or creating a window. The
    // parser can then use its source-text helpers, e.g. RemovePunctuation().
    CAdapt_ItView view;
    view.SetDocument(&doc);
    manager.AddDocument(&doc);
    manager.ActivateView(&view);

    SPList phrases;
    // Marker helpers may inspect phrases already built during this import.
    app.m_pSourcePhrases = &phrases;
    doc.RestoreCurrentDocVersion();
    doc.m_bUsfmStructEnabled = false; // No project or sidecar.
    bool ok = from == Format::Usfm ? LoadUsfm(app, doc, path, phrases, error)
                                  : LoadXml(doc, path, phrases, error);
    if (ok && view.IsUnstructuredData(&phrases))
    {
        error = wxT("input must contain structured USFM");
        ok = false;
    }
    if (ok)
        ok = operation(doc);

    delete app.m_pBuffer;
    app.m_pBuffer = nullptr;
    app.m_pSourcePhrases = nullptr;
    manager.ActivateView(&view, false);
    view.SetDocument(nullptr);
    manager.RemoveDocument(&doc);
    for (auto node = phrases.GetFirst(); node; node = node->GetNext())
        doc.DeleteSingleSrcPhrase(node->GetData(), false);
    for (size_t i = 0; i < styles.GetCount(); ++i)
        delete static_cast<USFMAnalysis*>(styles.Item(i));
    return ok;
}

template<typename Operation>
bool RunWithDocument(const wxString& path, Format from, wxString& error, const Operation& operation)
{
    wxApp::SetInitializerFunction(CreateConsoleApp);
    wxInitializer wx;
    if (!wx.IsOk())
    {
        error = wxT("could not initialize wxWidgets in console mode");
        return false;
    }
    delete wxLog::SetActiveTarget(new wxLogStderr);
    auto* console = wxApp::GetInstance();

    // The desktop initializes many scalar members in OnInit, which we cannot
    // run here. Static storage gives unused desktop state a zero baseline.
    static CAdapt_ItApp app;
    static CAdapt_ItDoc doc;
    gpApp = &app;
    wxApp::SetInstance(&app);
    const bool ok = WithDocument(app, doc, path, from, error, operation);
    wxApp::SetInstance(console);
    gpApp = nullptr;
    delete wxLog::SetActiveTarget(nullptr);
    return ok;
}

// Use a short name next to the destination, so publishing is atomic and
// does not require room for a suffix on the requested filename.
template<typename Write>
bool WriteOutput(const wxString& output, const Write& write)
{
    wxFileName destination(output);
    if (!destination.MakeAbsolute())
        return false;
    wxFile file;
    const wxString temp = wxFileName::CreateTempFileName(
        wxFileName(destination.GetPath(), wxT(".adaptit-")).GetFullPath(), &file);
    if (temp.empty())
        return false;

    // New documents keep the private temp-file mode. When replacing a file,
    // preserve its read/write/execute permissions for both output formats.
    wxStructStat existing;
    const wxString path = destination.GetFullPath();
    const bool replacing = wxStat(path, &existing) == 0;
    if (write(file) && (!replacing || fchmod(file.fd(), existing.st_mode & 0777) == 0) &&
        file.Close() && wxRename(temp, path) == 0)
        return true;
    file.Close();
    wxRemoveFile(temp);
    return false;
}

bool ExportSourceUsfm(const wxString& output, wxString& error)
{
    wxString source;
    RebuildSourceText(source, nullptr, false);
    PrepareSourceTextForExport(source, false, false);
    if (WriteOutput(output, [&](wxFile& file) { return WriteSourceText(file, source); }))
        return true;
    error = wxString::Format(wxT("could not write source USFM: %s"), output.c_str());
    return false;
}

bool ExportXml(CAdapt_ItDoc& doc, const wxString& output, wxString& error)
{
    // Match the desktop document defaults without calling InitializeFonts().
    gpApp->m_specialTextColor = wxColour(255, 0, 0);
    gpApp->m_reTranslnTextColor = wxColour(160, 80, 0);
    gpApp->m_navTextColor = wxColour(0, 255, 0);
    if (WriteOutput(output, [&](wxFile& file) { return doc.WriteDocumentXml(file); }))
        return true;
    error = wxString::Format(wxT("could not write Adapt It XML: %s"), output.c_str());
    return false;
}

void PrintUsage()
{
    std::cout << "Usage: adaptit-cli --help\n"
                 "       adaptit-cli convert --from usfm --to usfm --text source INPUT OUTPUT\n"
                 "       adaptit-cli convert --from usfm --to xml INPUT OUTPUT\n"
                 "       adaptit-cli convert --from xml --to usfm --text source INPUT OUTPUT\n"
                 "xml is the current native Adapt It document format.\n";
}

bool ParseConvert(int argc, char** argv, const char*& input, const char*& output,
                  Format& inputFormat, Format& outputFormat)
{
    std::string from, to, text;
    bool options = true;
    for (int i = 2; i < argc; ++i)
    {
        const std::string arg = argv[i];
        if (options && arg == "--")
            options = false;
        else if (options && !arg.empty() && arg.front() == '-')
        {
            std::string* value = arg == "--from" ? &from : arg == "--to" ? &to :
                                 arg == "--text" ? &text : nullptr;
            if (!value || !value->empty() || ++i == argc || argv[i][0] == '\0')
                return false;
            *value = argv[i];
        }
        else if (!input)
            input = argv[i];
        else if (!output)
            output = argv[i];
        else
            return false;
    }
    if (!input || !output)
        return false;
    inputFormat = from == "xml" ? Format::Xml : Format::Usfm;
    outputFormat = to == "xml" ? Format::Xml : Format::Usfm;
    return (to == "usfm" && (from == "usfm" || from == "xml") && text == "source") ||
           (from == "usfm" && to == "xml" && text.empty());
}
}

// The Linux build wraps main so we can reuse the desktop objects without
// calling the desktop entry point or starting GTK.
extern "C" int __wrap_main(int argc, char** argv)
{
    if (argc == 1 || (argc == 2 && std::strcmp(argv[1], "--help") == 0) ||
        (argc == 3 && std::strcmp(argv[1], "convert") == 0 && std::strcmp(argv[2], "--help") == 0))
    {
        PrintUsage();
        return 0;
    }

    const char* input = nullptr;
    const char* output = nullptr;
    Format from, to;
    if (std::strcmp(argv[1], "convert") != 0 || !ParseConvert(argc, argv, input, output, from, to))
    {
        std::cerr << "adaptit-cli: invalid or unsupported arguments; see --help\n";
        return 2;
    }

    const auto inputPath = wxString::FromUTF8(input);
    const auto outputPath = wxString::FromUTF8(output);
    if (inputPath.empty() || outputPath.empty() || wxFileName(inputPath).SameAs(wxFileName(outputPath)))
    {
        std::cerr << "adaptit-cli: provide distinct, nonempty UTF-8 input and output paths\n";
        return 2;
    }

    wxString error;
    const auto exportDocument = [&](CAdapt_ItDoc& doc)
    {
        return to == Format::Xml ? ExportXml(doc, outputPath, error) : ExportSourceUsfm(outputPath, error);
    };
    if (RunWithDocument(inputPath, from, error, exportDocument))
        return 0;
    std::cerr << "adaptit-cli: " << error.utf8_str().data() << '\n';
    return 1;
}
