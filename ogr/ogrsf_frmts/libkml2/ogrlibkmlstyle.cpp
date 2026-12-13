/******************************************************************************
 *
 * Project:  KML Translator
 * Purpose:  Implements OGRLIBKMLDriver
 * Author:   Brian Case, rush at winkey dot org
 *
 ******************************************************************************
 * Copyright (c) 2010, Brian Case
 * Copyright (c) 2011-2014, Even Rouault <even dot rouault at spatialys.com>
 *
 * SPDX-License-Identifier: MIT
 *****************************************************************************/

#include "libkml_headers.h"

#include <set>
#include <string>

#include "ogr_featurestyle.h"
#include "ogrlibkmlstyle.h"
#include "ogr_libkml.h"

using kmldom::BalloonStylePtr;
using kmldom::BgColorPtr;
using kmldom::ColorPtr;
using kmldom::DocumentPtr;
using kmldom::elementPtr;
using kmldom::featurePtr;
using kmldom::HeadingPtr;
using kmldom::HotSpotPtr;
using kmldom::HrefPtr;
using kmldom::IconStylePtr;
using kmldom::IconPtr;
using kmldom::ItemIconPtr;
using kmldom::KeyPtr;
using kmldom::KmlPtr;
using kmldom::LabelStylePtr;
using kmldom::LineStylePtr;
using kmldom::ListItemTypePtr;
using kmldom::ListStylePtr;
using kmldom::PairPtr;
using kmldom::KmlParserPtr;
using kmldom::PolyStylePtr;
using kmldom::ScalePtr;
using kmldom::StyleMapPtr;
using kmldom::StyleUrlPtr;
using kmldom::StylePtr;
using kmldom::TextPtr;
using kmldom::WidthPtr;
using kmldom::XPtr;
using kmldom::YPtr;

/******************************************************************************
 Generic function to parse a stylestring and add to a kml style.

Args:
            pszStyleString  the stylestring to parse
            poKmlStyle      the kml style to add to (or NULL)
            poKmlFactory    the kml dom factory

Returns:
            the kml style

******************************************************************************/

StylePtr addstylestring2kml(const char *pszStyleString, StylePtr poKmlStyle,
                            elementPtr poKmlFeature)
{
    /***** just bail now if stylestring is empty *****/
    if (!pszStyleString || !*pszStyleString)
    {
        return poKmlStyle;
    }

    LineStylePtr poKmlLineStyle = nullptr;
    PolyStylePtr poKmlPolyStyle = nullptr;
    IconStylePtr poKmlIconStyle = nullptr;
    LabelStylePtr poKmlLabelStyle = nullptr;

    /***** create and init a style manager with the style string *****/
    OGRStyleMgr *const poOgrSM = new OGRStyleMgr;

    poOgrSM->InitStyleString(pszStyleString);

    /***** loop though the style parts *****/
    for (int i = 0; i < poOgrSM->GetPartCount(nullptr); i++)
    {
        OGRStyleTool *poOgrST = poOgrSM->GetPart(i, nullptr);

        if (!poOgrST)
        {
            continue;
        }

        switch (poOgrST->GetType())
        {
            case OGRSTCPen:
            {
                poKmlLineStyle = kmldom::LineStyle::Make();

                OGRStylePen *poStylePen =
                    cpl::down_cast<OGRStylePen *>(poOgrST);

                /***** pen color *****/
                GBool nullcheck = FALSE;
                const char *const pszColor = poStylePen->Color(nullcheck);

                int nR = 0;
                int nG = 0;
                int nB = 0;
                int nA = 0;
                if (!nullcheck &&
                    poStylePen->GetRGBFromString(pszColor, nR, nG, nB, nA))
                {
                    ColorPtr poKmlColor = kmldom::Color::Make();
                    poKmlColor->Consume(
                        kmldom::Color::CreateColorField(nA, nB, nG, nR));
                    poKmlLineStyle->Consume(poKmlColor);
                }
                poStylePen->SetUnit(OGRSTUPixel);
                double dfWidth = poStylePen->Width(nullcheck);

                if (nullcheck)
                    dfWidth = 1.0;

                WidthPtr poKmlWidth = kmldom::Width::Make();
                poKmlWidth->Consume(kmldom::Field::Create(kmldom::Type_value, dfWidth));
                poKmlLineStyle->Consume(poKmlWidth);

                break;
            }
            case OGRSTCBrush:
            {
                OGRStyleBrush *const poStyleBrush =
                    cpl::down_cast<OGRStyleBrush *>(poOgrST);

                /***** brush color *****/
                GBool nullcheck = FALSE;
                const char *pszColor = poStyleBrush->ForeColor(nullcheck);

                int nR = 0;
                int nG = 0;
                int nB = 0;
                int nA = 0;
                if (!nullcheck &&
                    poStyleBrush->GetRGBFromString(pszColor, nR, nG, nB, nA))
                {
                    ColorPtr poKmlColor = kmldom::Color::Make();
                    poKmlColor->Consume(
                        kmldom::Color::CreateColorField(nA, nB, nG, nR));
                    poKmlPolyStyle->Consume(poKmlColor);
                }
                break;
            }
            case OGRSTCSymbol:
            {
                OGRStyleSymbol *const poStyleSymbol =
                    cpl::down_cast<OGRStyleSymbol *>(poOgrST);

                /***** id (kml icon) *****/
                GBool nullcheck = FALSE;
                const char *pszId = poStyleSymbol->Id(nullcheck);

                if (!nullcheck)
                {
                    if (!poKmlIconStyle)
                        poKmlIconStyle = kmldom::IconStyle::Make();

                    /***** split it at the ,'s *****/
                    char **papszTokens = CSLTokenizeString2(
                        pszId, ",",
                        CSLT_HONOURSTRINGS | CSLT_STRIPLEADSPACES |
                            CSLT_STRIPENDSPACES);

                    if (papszTokens)
                    {
                        // Just take the first one.
                        // TODO: Come up with a better idea.
                        if (papszTokens[0])
                        {
                            IconPtr poKmlIcon =
                                kmldom::Icon::Make();
                            HrefPtr poKmlHref = kmldom::Href::Make();
                            poKmlHref->Consume(kmldom::Field::Create(kmldom::Type_value, papszTokens[0]));
                            poKmlIcon->Consume(poKmlHref);
                            poKmlIconStyle->Consume(poKmlIcon);
                        }

                        CSLDestroy(papszTokens);
                    }
                }

                /***** heading *****/
                double heading = poStyleSymbol->Angle(nullcheck);

                if (!nullcheck)
                {
                    if (!poKmlIconStyle)
                        poKmlIconStyle = kmldom::IconStyle::Make();
                    HeadingPtr poKmlHeading = kmldom::Heading::Make();
                    poKmlHeading->Consume(kmldom::Field::Create(
                        kmldom::Type_value, heading));
                    poKmlIconStyle->Consume(poKmlHeading);
                }

                /***** scale *****/
                double dfScale = poStyleSymbol->Size(nullcheck);

                if (!nullcheck)
                {
                    if (!poKmlIconStyle)
                        poKmlIconStyle = kmldom::IconStyle::Make();

                    ScalePtr poKmlScale = kmldom::Scale::Make();
                    poKmlScale->Consume(kmldom::Field::Create(
                        kmldom::Type_value, dfScale));
                    poKmlIconStyle->Consume(poKmlScale);
                }

                /***** color *****/
                const char *const pszcolor = poStyleSymbol->Color(nullcheck);

                int nR = 0;
                int nG = 0;
                int nB = 0;
                int nA = 0;
                if (!nullcheck &&
                    poOgrST->GetRGBFromString(pszcolor, nR, nG, nB, nA))
                {
                    ColorPtr poKmlColor = kmldom::Color::Make();
                    poKmlColor->Consume(
                        kmldom::Color::CreateColorField(nA, nB, nG, nR));
                    poKmlIconStyle->Consume(poKmlColor);
                }

                /***** hotspot *****/

                double dfDx = poStyleSymbol->SpacingX(nullcheck);
                GBool nullcheck2 = FALSE;
                double dfDy = poStyleSymbol->SpacingY(nullcheck2);

                if (!nullcheck && !nullcheck2)
                {
                    if (!poKmlIconStyle)
                        poKmlIconStyle = kmldom::IconStyle::Make();

                    HotSpotPtr poKmlHotSpot = kmldom::HotSpot::Make();
                    if (poKmlHotSpot)
                    {
                        XPtr poKmlX = kmldom::X::Make();
                        poKmlX->Consume(kmldom::Field::Create(
                            kmldom::Type_value, dfDx));
                        YPtr poKmlY = kmldom::Y::Make();
                        poKmlY->Consume(kmldom::Field::Create(
                            kmldom::Type_value, dfDy));
                        poKmlHotSpot->Consume(poKmlX);
                        poKmlHotSpot->Consume(poKmlY);

                        poKmlIconStyle->Consume(poKmlHotSpot);
                    }
                }

                break;
            }
            case OGRSTCLabel:
            {
                GBool nullcheck;
                GBool nullcheck2;

                OGRStyleLabel *poStyleLabel =
                    cpl::down_cast<OGRStyleLabel *>(poOgrST);

                /***** color *****/
                const char *pszcolor = poStyleLabel->ForeColor(nullcheck);

                int nR = 0;
                int nG = 0;
                int nB = 0;
                int nA = 0;
                if (!nullcheck &&
                    poStyleLabel->GetRGBFromString(pszcolor, nR, nG, nB, nA))
                {
                    if (!poKmlLabelStyle)
                        poKmlLabelStyle = kmldom::LabelStyle::Make();
                    ColorPtr poKmlColor = kmldom::Color::Make();
                    poKmlColor->Consume(
                        kmldom::Color::CreateColorField(nA, nB, nG, nR));
                    poKmlLabelStyle->Consume(poKmlColor);
                }

                /***** scale *****/
                double dfScale = poStyleLabel->Stretch(nullcheck);

                if (!nullcheck)
                {
                    dfScale /= 100.0;
                    if (!poKmlLabelStyle)
                        poKmlLabelStyle = kmldom::LabelStyle::Make();
                    ScalePtr poKmlScale = kmldom::Scale::Make();
                    poKmlScale->Consume(kmldom::Field::Create(
                        kmldom::Type_value, dfScale));
                    poKmlLabelStyle->Consume(poKmlScale);
                }

                /***** heading *****/
                const double heading = poStyleLabel->Angle(nullcheck);

                if (!nullcheck)
                {
                    if (!poKmlIconStyle)
                    {
                        poKmlIconStyle = kmldom::IconStyle::Make();
                        const IconPtr poKmlIcon =
                            kmldom::Icon::Make();
                        poKmlIconStyle->Consume(poKmlIcon);
                    }

                    HeadingPtr poKmlHeading = kmldom::Heading::Make();
                    poKmlHeading->Consume(kmldom::Field::Create(
                        kmldom::Type_value, heading));
                    poKmlIconStyle->Consume(poKmlHeading);
                }

                /***** hotspot *****/
                const double dfDx = poStyleLabel->SpacingX(nullcheck);
                const double dfDy = poStyleLabel->SpacingY(nullcheck2);

                if (!nullcheck && !nullcheck2)
                {
                    if (!poKmlIconStyle)
                    {
                        poKmlIconStyle = kmldom::IconStyle::Make();
                        const IconPtr poKmlIcon =
                            kmldom::Icon::Make();
                        poKmlIconStyle->Consume(poKmlIcon);
                    }

                    HotSpotPtr poKmlHotSpot = kmldom::HotSpot::Make();
                    if (poKmlHotSpot)
                    {
                        XPtr poKmlX = kmldom::X::Make();
                        poKmlX->Consume(kmldom::Field::Create(
                            kmldom::Type_x, dfDx));
                        YPtr poKmlY = kmldom::Y::Make();
                        poKmlY->Consume(kmldom::Field::Create(
                            kmldom::Type_y, dfDy));
                        poKmlHotSpot->Consume(poKmlX);
                        poKmlHotSpot->Consume(poKmlY);

                        poKmlIconStyle->Consume(poKmlHotSpot);
                    }
                }

                /***** label text *****/
                const char *const pszText = poStyleLabel->TextString(nullcheck);

                if (!nullcheck && poKmlFeature)
                {
                    poKmlFeature->Consume(kmldom::Field::Create(
                        kmldom::Type_name, pszText));
                }

                break;
            }
            case OGRSTCNone:
            default:
            {
                break;
            }
        }

        delete poOgrST;
    }

    if (poKmlLineStyle)
        poKmlStyle->Consume(poKmlLineStyle);

    if (poKmlPolyStyle)
        poKmlStyle->Consume(poKmlPolyStyle);

    if (poKmlIconStyle)
        poKmlStyle->Consume(poKmlIconStyle);

    if (poKmlLabelStyle)
        poKmlStyle->Consume(poKmlLabelStyle);

    delete poOgrSM;

    return poKmlStyle;
}

/******************************************************************************
 Translate a KML color string to an OGR style color string.

 KML stores colors as

   aabbggrr

 while OGR style strings expect

   #rrggbbaa

 Args:
            osKmlColor     KML color string

 Returns:
            OGR style color string

******************************************************************************/

static std::string KmlColorToOgrColor(const std::string &osKmlColor)
{
    if (osKmlColor.size() != 8)
        return std::string();

    char szColor[10] = {};

    snprintf(szColor, sizeof(szColor), "#%c%c%c%c%c%c%c%c", osKmlColor[6],
             osKmlColor[7], osKmlColor[4], osKmlColor[5], osKmlColor[2],
             osKmlColor[3], osKmlColor[0], osKmlColor[1]);

    return szColor;
}

/******************************************************************************
 kml2pen
******************************************************************************/

static OGRStylePen *kml2pen(LineStylePtr poKmlLineStyle,
                            OGRStylePen *poOgrStylePen)
{
    if (!poOgrStylePen)
        poOgrStylePen = new OGRStylePen();

    /***** <LineStyle> should always have a width in pixels *****/
    poOgrStylePen->SetUnit(OGRSTUPixel);

    /***** width *****/
    if (poKmlLineStyle->has_Width())
        poOgrStylePen->SetWidth(stod(poKmlLineStyle->get_Width()->get_value()));

    /***** color *****/
    if (poKmlLineStyle->has_Color())
        poOgrStylePen->SetColor(
            KmlColorToOgrColor(poKmlLineStyle->get_Color()->get_value())
                .c_str());

    return poOgrStylePen;
}

/******************************************************************************
 kml2brush
******************************************************************************/

static OGRStyleBrush *kml2brush(PolyStylePtr poKmlPolyStyle,
                                OGRStyleBrush *poOgrStyleBrush)
{
    if (!poOgrStyleBrush)
        poOgrStyleBrush = new OGRStyleBrush();

    /***** color *****/
    if (poKmlPolyStyle->has_Color())
        poOgrStyleBrush->SetForeColor(
            KmlColorToOgrColor(poKmlPolyStyle->get_Color()->get_value())
                .c_str());

    return poOgrStyleBrush;
}

/******************************************************************************
 kml2symbol
******************************************************************************/

static OGRStyleSymbol *kml2symbol(IconStylePtr poKmlIconStyle,
                                  OGRStyleSymbol *poOgrStyleSymbol)
{
    if (!poOgrStyleSymbol)
        poOgrStyleSymbol = new OGRStyleSymbol();

    /***** id (kml icon) *****/
    if (poKmlIconStyle->has_Icon())
    {
        IconPtr poKmlIcon = poKmlIconStyle->get_Icon();

        if (poKmlIcon->has_Href())
        {
            std::string oIcon = "\"";
            oIcon.append(poKmlIcon->get_Href()->get_value());
            oIcon.append("\"");
            poOgrStyleSymbol->SetId(oIcon.c_str());
        }
    }

    /***** heading *****/
    if (poKmlIconStyle->has_Heading())
        poOgrStyleSymbol->SetAngle(stod(poKmlIconStyle->get_Heading()->get_value()));

    /***** scale *****/
    if (poKmlIconStyle->has_Scale())
        poOgrStyleSymbol->SetSize(stod(poKmlIconStyle->get_Scale()->get_value()));

    /***** color *****/
    if (poKmlIconStyle->has_Color())
        poOgrStyleSymbol->SetColor(
            KmlColorToOgrColor(poKmlIconStyle->get_Color()->get_value())
                .c_str());

    /***** hotspot *****/
    if (poKmlIconStyle->has_HotSpot())
    {
        const HotSpotPtr poKmlHotSpot = poKmlIconStyle->get_HotSpot();

        if (poKmlHotSpot->has_x())
            poOgrStyleSymbol->SetSpacingX(stod(poKmlHotSpot->get_x()));
        if (poKmlHotSpot->has_y())
            poOgrStyleSymbol->SetSpacingY(stod(poKmlHotSpot->get_y()));
    }

    return poOgrStyleSymbol;
}

/******************************************************************************
 kml2label
******************************************************************************/

static OGRStyleLabel *kml2label(LabelStylePtr poKmlLabelStyle,
                                OGRStyleLabel *poOgrStyleLabel)
{
    if (!poOgrStyleLabel)
        poOgrStyleLabel = new OGRStyleLabel();

    /***** color *****/
    if (poKmlLabelStyle->has_Color())
        poOgrStyleLabel->SetForColor(
            KmlColorToOgrColor(poKmlLabelStyle->get_Color()->get_value())
                .c_str());

    if (poKmlLabelStyle->has_Scale())
    {
        double dfScale = stod(poKmlLabelStyle->get_Scale()->get_value());
        dfScale *= 100.0;

        poOgrStyleLabel->SetStretch(dfScale);
    }

    return poOgrStyleLabel;
}

/******************************************************************************
 Function to add a kml style to a style table.
******************************************************************************/

static void kml2styletable(OGRStyleTable *poOgrStyleTable, StylePtr poKmlStyle)
{
    /***** No reason to add it if it don't have an id. *****/
    if (!poKmlStyle->has_id())
    {
        CPLError(CE_Warning, CPLE_AppDefined, "ERROR parsing kml Style: No id");
        return;
    }

    OGRStyleMgr *poOgrSM = new OGRStyleMgr(poOgrStyleTable);

    poOgrSM->InitStyleString(nullptr);

    /***** read the style *****/
    kml2stylestring(poKmlStyle, poOgrSM);

    /***** add the style to the style table *****/
    const std::string oName = poKmlStyle->get_id();

    poOgrSM->AddStyle(CPLString().Printf("%s", oName.c_str()), nullptr);

    /***** Cleanup the style manager. *****/
    delete poOgrSM;
}

/******************************************************************************
 Function to follow the kml stylemap if one exists.
******************************************************************************/

elementPtr
StyleFromStyleSelector(const elementPtr &poKmlStyleSelector,
                       OGRStyleTable *poStyleTable)
{
    /***** Is it a style? *****/
    if (poKmlStyleSelector->Type() == kmldom::Type_Style)
        return poKmlStyleSelector;

    /***** Is it a style map? *****/

    else if (poKmlStyleSelector->Type() == kmldom::Type_StyleMap)
        return StyleFromStyleMap(
            std::static_pointer_cast<kmldom::StyleMap>(poKmlStyleSelector),
            poStyleTable);

    /***** Not a style or a style map. *****/
    return nullptr;
}

/******************************************************************************
 kml2stylemgr
******************************************************************************/

void kml2stylestring(StylePtr poKmlStyle, OGRStyleMgr *poOgrSM)

{
    OGRStyleMgr *const poOgrNewSM = new OGRStyleMgr(nullptr);

    /***** linestyle / pen *****/
    if (poKmlStyle->has_LineStyle())
    {
        poOgrNewSM->InitStyleString(nullptr);

        LineStylePtr poKmlLineStyle = poKmlStyle->get_LineStyle();

        OGRStyleTool *poOgrTmpST = nullptr;
        for (int i = 0; i < poOgrSM->GetPartCount(nullptr); i++)
        {
            OGRStyleTool *poOgrST = poOgrSM->GetPart(i, nullptr);

            if (!poOgrST)
                continue;

            if (poOgrST->GetType() == OGRSTCPen && poOgrTmpST == nullptr)
            {
                poOgrTmpST = poOgrST;
            }
            else
            {
                poOgrNewSM->AddPart(poOgrST);
                delete poOgrST;
            }
        }

        OGRStylePen *poOgrStylePen =
            kml2pen(std::move(poKmlLineStyle),
                    cpl::down_cast<OGRStylePen *>(poOgrTmpST));

        poOgrNewSM->AddPart(poOgrStylePen);

        delete poOgrStylePen;
        poOgrSM->InitStyleString(poOgrNewSM->GetStyleString(nullptr));
    }

    /***** polystyle / brush *****/
    if (poKmlStyle->has_PolyStyle())
    {
        poOgrNewSM->InitStyleString(nullptr);

        PolyStylePtr poKmlPolyStyle = poKmlStyle->get_PolyStyle();

        OGRStyleTool *poOgrTmpST = nullptr;
        for (int i = 0; i < poOgrSM->GetPartCount(nullptr); i++)
        {
            OGRStyleTool *poOgrST = poOgrSM->GetPart(i, nullptr);

            if (!poOgrST)
                continue;

            if (poOgrST->GetType() == OGRSTCBrush && poOgrTmpST == nullptr)
            {
                poOgrTmpST = poOgrST;
            }
            else
            {
                poOgrNewSM->AddPart(poOgrST);
                delete poOgrST;
            }
        }

        OGRStyleBrush *poOgrStyleBrush =
            kml2brush(std::move(poKmlPolyStyle),
                      cpl::down_cast<OGRStyleBrush *>(poOgrTmpST));

        poOgrNewSM->AddPart(poOgrStyleBrush);

        delete poOgrStyleBrush;
        poOgrSM->InitStyleString(poOgrNewSM->GetStyleString(nullptr));
    }

    /***** iconstyle / symbol *****/
    if (poKmlStyle->has_IconStyle())
    {
        poOgrNewSM->InitStyleString(nullptr);

        IconStylePtr poKmlIconStyle = poKmlStyle->get_IconStyle();

        OGRStyleTool *poOgrTmpST = nullptr;
        for (int i = 0; i < poOgrSM->GetPartCount(nullptr); i++)
        {
            OGRStyleTool *poOgrST = poOgrSM->GetPart(i, nullptr);

            if (!poOgrST)
                continue;

            if (poOgrST->GetType() == OGRSTCSymbol && poOgrTmpST == nullptr)
            {
                poOgrTmpST = poOgrST;
            }
            else
            {
                poOgrNewSM->AddPart(poOgrST);
                delete poOgrST;
            }
        }

        OGRStyleSymbol *poOgrStyleSymbol =
            kml2symbol(std::move(poKmlIconStyle),
                       cpl::down_cast<OGRStyleSymbol *>(poOgrTmpST));

        poOgrNewSM->AddPart(poOgrStyleSymbol);

        delete poOgrStyleSymbol;
        poOgrSM->InitStyleString(poOgrNewSM->GetStyleString(nullptr));
    }

    /***** labelstyle / label *****/
    if (poKmlStyle->has_LabelStyle())
    {
        poOgrNewSM->InitStyleString(nullptr);

        LabelStylePtr poKmlLabelStyle = poKmlStyle->get_LabelStyle();

        OGRStyleTool *poOgrTmpST = nullptr;
        for (int i = 0; i < poOgrSM->GetPartCount(nullptr); i++)
        {
            OGRStyleTool *poOgrST = poOgrSM->GetPart(i, nullptr);

            if (!poOgrST)
                continue;

            if (poOgrST->GetType() == OGRSTCLabel && poOgrTmpST == nullptr)
            {
                poOgrTmpST = poOgrST;
            }
            else
            {
                poOgrNewSM->AddPart(poOgrST);
                delete poOgrST;
            }
        }

        OGRStyleLabel *poOgrStyleLabel =
            kml2label(poKmlLabelStyle,
                      cpl::down_cast<OGRStyleLabel *>(poOgrTmpST));

        poOgrNewSM->AddPart(poOgrStyleLabel);

        delete poOgrStyleLabel;
        poOgrSM->InitStyleString(poOgrNewSM->GetStyleString(nullptr));
    }

    delete poOgrNewSM;
}

/******************************************************************************
 Function to get the container from the kmlroot.

 Args:          poKmlRoot   the root element

 Returns:       root if its a container, if its a kml the container it
                contains, or NULL

******************************************************************************/

static elementPtr MyGetContainerFromRoot(elementPtr poKmlRoot)
{
    elementPtr poKmlContainer = nullptr;

    if (poKmlRoot)
    {
        /***** skip over the <kml> we want the container *****/
        if (poKmlRoot->Type() == kmldom::Type_Kml)
        {
            KmlPtr poKmlKml = std::static_pointer_cast<kmldom::Kml>(poKmlRoot);

            if (poKmlKml && poKmlKml->has_Document())
                poKmlContainer = poKmlKml->get_Document();
            else if (poKmlKml && poKmlKml->has_Folder())
                poKmlContainer = poKmlKml->get_Folder();
            else if (poKmlKml->has_Placemark())
            {
                poKmlContainer = kmldom::Document::Make();
                poKmlContainer->Consume(poKmlKml->get_Placemark());
            }
        }
        else if (poKmlRoot->Type() == kmldom::Type_Document || poKmlRoot->Type() == kmldom::Type_Folder)
        {
            poKmlContainer = poKmlRoot;
        }
    }

    return poKmlContainer;
}

static elementPtr StyleFromStyleURL(const StyleMapPtr &stylemap,
                                          const std::string &styleurl,
                                          OGRStyleTable *poStyleTable)
{
    // TODO:: Parse the styleURL.
    char *pszUrl = CPLStrdup(styleurl.c_str());
    char *pszStyleMapId = CPLStrdup(stylemap->get_id().c_str());

    /***** Is it an internal style ref that starts with a #? *****/
    if (*pszUrl == '#' && poStyleTable)
    {
        /***** Search the style table for the style we *****/
        /***** want and copy it back into the table.   *****/
        const char *pszTest = poStyleTable->Find(pszUrl + 1);
        if (pszTest)
        {
            poStyleTable->AddStyle(pszStyleMapId, pszTest);
        }
    }

    /***** We have a real URL and need to go out and fetch it *****/
    /***** FIXME this could be a relative path in a kmz *****/
    else if (strchr(pszUrl, '#'))
    {
        const char *pszFetch =
            CPLGetConfigOption("LIBKML_EXTERNAL_STYLE", "no");
        if (CPLTestBool(pszFetch))
        {
            /***** Lets go out and fetch the style from the external URL *****/
            char *pszUrlTmp = CPLStrdup(pszUrl);
            char *pszPound = strchr(pszUrlTmp, '#');
            char *pszRemoteStyleName = nullptr;
            // Chop off the stuff (style id) after the URL
            if (pszPound != nullptr)
            {
                *pszPound = '\0';
                pszRemoteStyleName = pszPound + 1;
            }

            /***** try it as a url then a file *****/
            VSILFILE *fp = nullptr;
            if ((fp = VSIFOpenL(
                     CPLFormFilenameSafe("/vsicurl/", pszUrlTmp, nullptr)
                         .c_str(),
                     "r")) != nullptr ||
                (fp = VSIFOpenL(pszUrlTmp, "r")) != nullptr)
            {
                char szbuf[1025] = {};
                std::string oStyle = "";

                /***** loop, read and copy to a string *****/
                do
                {
                    const size_t nRead =
                        VSIFReadL(szbuf, 1, sizeof(szbuf) - 1, fp);
                    if (nRead == 0)
                        break;

                    /***** copy buf to the string *****/
                    szbuf[nRead] = '\0';
                    oStyle.append(szbuf);
                } while (!VSIFEofL(fp) && !VSIFErrorL(fp));

                VSIFCloseL(fp);

                /***** parse the kml into the dom *****/
                std::string oKmlErrors;
                KmlParserPtr poKmlParser = kmldom::KmlParser::Create();
                elementPtr poKmlRoot = poKmlParser->Parse(oStyle, &oKmlErrors);

                if (!poKmlRoot)
                {
                    CPLError(CE_Warning, CPLE_OpenFailed,
                             "ERROR parsing style kml %s :%s", pszUrlTmp,
                             oKmlErrors.c_str());
                    CPLFree(pszUrlTmp);
                    CPLFree(pszUrl);
                    CPLFree(pszStyleMapId);

                    return nullptr;
                }

                /***** get the root container *****/
                elementPtr poKmlContainer;
                if (!(poKmlContainer = MyGetContainerFromRoot(poKmlRoot)))
                {
                    CPLFree(pszUrlTmp);
                    CPLFree(pszUrl);
                    CPLFree(pszStyleMapId);

                    return nullptr;
                }

                /**** parse the styles into the table *****/
                if (poKmlContainer->Type() == kmldom::Type_Document)
                    ParseStyles(std::static_pointer_cast<kmldom::Document>(poKmlContainer), &poStyleTable);

                /***** look for the style we need to map to in the table *****/
                const char *pszTest = poStyleTable->Find(pszRemoteStyleName);

                /***** if found copy it to the table as a new style *****/
                if (pszTest)
                    poStyleTable->AddStyle(pszStyleMapId, pszTest);
            }
            CPLFree(pszUrlTmp);
        }
    }

    /***** FIXME Add support here for relative links inside KML. *****/
    CPLFree(pszUrl);
    CPLFree(pszStyleMapId);

    return nullptr;
}

elementPtr StyleFromStyleMap(const StyleMapPtr &poKmlStyleMap,
                                   OGRStyleTable *poStyleTable)
{
    /***** check the config option to see if the    *****/
    /***** user wants normal or highlighted mapping *****/
    const char *pszStyleMapKey =
        CPLGetConfigOption("LIBKML_STYLEMAP_KEY", "normal");
    const int nStyleMapKey = EQUAL(pszStyleMapKey, "highlight")
                                 ? kmldom::kmlSTYLESTATE_HIGHLIGHT
                                 : kmldom::kmlSTYLESTATE_NORMAL;

    /*****  Loop through the stylemap pairs and look for the "normal" one *****/
    for (size_t i = 0; i < poKmlStyleMap->get_Pair_array_size(); ++i)
    {
        PairPtr myPair = poKmlStyleMap->get_Pair_array_at(i);

        /***** is it the right one of the pair? *****/
        if (std::stoi(myPair->get_Key()->get_value()) == nStyleMapKey)
        {
            if (myPair->has_StyleMap())
                return StyleFromStyleSelector(myPair->get_StyleMap(),
                                              poStyleTable);
            else if (myPair->has_StyleUrl())
                return StyleFromStyleURL(poKmlStyleMap,
                                         myPair->get_StyleUrl()->get_value(),
                                         poStyleTable);
        }
    }

    return nullptr;
}

/******************************************************************************
 Function to parse a style table out of a document.
******************************************************************************/

void ParseStyles(DocumentPtr poKmlDocument, OGRStyleTable **poStyleTable)
{
    /***** if document is null just bail now *****/
    if (!poKmlDocument)
        return;

    /***** loop over the Styles *****/
    const size_t nKmlStyles = poKmlDocument->get_StyleSelector_array_size();

    /***** Lets first build the style table.    *****/
    /***** to begin this is just proper styles. *****/
    for (size_t iKmlStyle = 0; iKmlStyle < nKmlStyles; iKmlStyle++)
    {
        elementPtr poKmlStyleElement =
            poKmlDocument->get_StyleSelector_array_at(iKmlStyle);
        /***** Everything that is not a style you skip *****/
        if (!poKmlStyleElement->Type() == kmldom::Type_Style)
            continue;

        StylePtr poKmlStyle = std::static_pointer_cast<kmldom::Style>(poKmlStyleElement);

        /***** We need to check to see if this is the first style. if it *****/
        /***** is we will not have a style table and need to create one  *****/

        if (!*poStyleTable)
            *poStyleTable = new OGRStyleTable();

        kml2styletable(*poStyleTable, poKmlStyle);
    }

    /***** Now we have to loop back around and get the style maps. We    *****/
    /***** have to do this a second time since the stylemap might matter *****/
    /***** and we are just looping reference styles that are farther     *****/
    /***** down in the file. Order through the XML as it is parsed.      *****/

    for (size_t iKmlStyle = 0; iKmlStyle < nKmlStyles; iKmlStyle++)
    {
        elementPtr poKmlStyleElement =
            poKmlDocument->get_StyleSelector_array_at(iKmlStyle);

        /***** Everything that is not a stylemap you skip *****/
        if (!poKmlStyleElement->Type() == kmldom::Type_StyleMap)
            continue;

        StyleMapPtr poKmlStyleMap =
            std::static_pointer_cast<kmldom::StyleMap>(poKmlStyleElement);

        /***** We need to check to see if this is the first style. if it *****/
        /***** is we will not have a style table and need to create one  *****/
        if (!*poStyleTable)
            *poStyleTable = new OGRStyleTable();

        /***** copy the style the style map points to since *****/

        char *pszStyleMapId = CPLStrdup(poKmlStyleMap->get_id().c_str());
        elementPtr poKmlStyle =
            StyleFromStyleMap(poKmlStyleMap, *poStyleTable);
        if (!poKmlStyle)
        {
            CPLFree(pszStyleMapId);
            continue;
        }
        char *pszStyleId = CPLStrdup(poKmlStyle->get_id().c_str());

        kml2styletable(*poStyleTable, std::static_pointer_cast<kmldom::Style>(poKmlStyle));

        // Change the name of the new style in the style table

        const char *pszTest = (*poStyleTable)->Find(pszStyleId);
        // If we found the style we want in the style table we...
        if (pszTest)
        {
            (*poStyleTable)->AddStyle(pszStyleMapId, pszTest);
            (*poStyleTable)->RemoveStyle(pszStyleId);
        }
        CPLFree(pszStyleId);
        CPLFree(pszStyleMapId);
    }
}

/******************************************************************************
 Function to add a style table to a kml container.
******************************************************************************/

void styletable2kml(OGRStyleTable *poOgrStyleTable, elementPtr poKmlContainer, CSLConstList papszOptions)
{
    /***** just return if the styletable is null *****/
    if (!poOgrStyleTable)
        return;

    std::set<CPLString> aoSetNormalStyles;
    std::set<CPLString> aoSetHighlightStyles;
    poOgrStyleTable->ResetStyleStringReading();

    // Collect styles that end with _normal or _highlight.
    while (poOgrStyleTable->GetNextStyle() != nullptr)
    {
        const char *pszStyleName = poOgrStyleTable->GetLastStyleName();

        if (strlen(pszStyleName) > strlen("_normal") &&
            EQUAL(pszStyleName + strlen(pszStyleName) - strlen("_normal"),
                  "_normal"))
        {
            CPLString osName(pszStyleName);
            osName.resize(strlen(pszStyleName) - strlen("_normal"));
            aoSetNormalStyles.insert(std::move(osName));
        }
        else if (strlen(pszStyleName) > strlen("_highlight") &&
                 EQUAL(pszStyleName + strlen(pszStyleName) -
                           strlen("_highlight"),
                       "_highlight"))
        {
            CPLString osName(pszStyleName);
            osName.resize(strlen(pszStyleName) - strlen("_highlight"));
            aoSetHighlightStyles.insert(std::move(osName));
        }
    }

    /***** parse the style table *****/
    poOgrStyleTable->ResetStyleStringReading();

    const char *pszStyleString = nullptr;
    while ((pszStyleString = poOgrStyleTable->GetNextStyle()) != nullptr)
    {
        const char *pszStyleName = poOgrStyleTable->GetLastStyleName();

        if (aoSetNormalStyles.find(pszStyleName) != aoSetNormalStyles.end() &&
            aoSetHighlightStyles.find(pszStyleName) !=
                aoSetHighlightStyles.end())
        {
            continue;
        }

        /***** add the style header to the kml *****/
        StylePtr poKmlStyle = kmldom::Style::Make();

        poKmlStyle->Consume(kmldom::Field::Create(kmldom::Type_id, pszStyleName));

        /***** parse the style string *****/
        addstylestring2kml(pszStyleString, poKmlStyle, nullptr);

        /***** add balloon style *****/
        const char *pszBalloonStyleBgColor = CSLFetchNameValue(
            papszOptions, CPLSPrintf("%s_balloonstyle_bgcolor", pszStyleName));
        const char *pszBalloonStyleText = CSLFetchNameValue(
            papszOptions, CPLSPrintf("%s_balloonstyle_text", pszStyleName));
        int nR = 0;
        int nG = 0;
        int nB = 0;
        int nA = 0;
        OGRStylePen oStyleTool;
        if ((pszBalloonStyleBgColor != nullptr &&
             oStyleTool.GetRGBFromString(pszBalloonStyleBgColor, nR, nG, nB,
                                         nA)) ||
            pszBalloonStyleText != nullptr)
        {
            const BalloonStylePtr poKmlBalloonStyle =
                kmldom::BalloonStyle::Make();
            if (pszBalloonStyleBgColor != nullptr &&
                oStyleTool.GetRGBFromString(pszBalloonStyleBgColor, nR, nG, nB,
                                            nA))
            {
                BgColorPtr bgcolor = kmldom::BgColor::Make();
                bgcolor->Consume(
                    kmldom::Color::CreateColorField(nA, nB, nG, nR));
                poKmlBalloonStyle->Consume(bgcolor);
            }
            if (pszBalloonStyleText != nullptr)
            {
                TextPtr text = kmldom::Text::Make();
                text->Consume(kmldom::Field::Create(kmldom::Type_value,
                                                    pszBalloonStyleText));
                poKmlBalloonStyle->Consume(text);
            }
            poKmlStyle->Consume(poKmlBalloonStyle);
        }

        /***** add the style to the container *****/
        const DocumentPtr poKmlDocument = std::static_pointer_cast<kmldom::Document>(poKmlContainer);
        poKmlDocument->Consume(poKmlStyle);
    }

    // Find style name that end with _normal and _highlight to create
    // a StyleMap from both.
    std::set<CPLString>::iterator aoSetNormalStylesIter =
        aoSetNormalStyles.begin();
    for (; aoSetNormalStylesIter != aoSetNormalStyles.end();
         ++aoSetNormalStylesIter)
    {
        CPLString osStyleName(*aoSetNormalStylesIter);
        if (aoSetHighlightStyles.find(osStyleName) !=
            aoSetHighlightStyles.end())
        {
            StyleMapPtr poKmlStyleMap = kmldom::StyleMap::Make();
            poKmlStyleMap->Consume(kmldom::Field::Create(kmldom::Type_id, osStyleName));

            PairPtr poKmlPairNormal = kmldom::Pair::Make();
            KeyPtr poKmlKeyNormal = kmldom::Key::Make();
            poKmlKeyNormal->Consume(kmldom::Key::CreateEnumField(kmldom::kmlSTYLESTATE_NORMAL));
            poKmlPairNormal->Consume(poKmlKeyNormal);

            StyleUrlPtr poKmlStyleUrlNormal = kmldom::StyleUrl::Make();
            poKmlStyleUrlNormal->Consume(kmldom::Field::Create(
                kmldom::Type_value,
                CPLSPrintf("#%s_normal", osStyleName.c_str())));
            poKmlPairNormal->Consume(poKmlStyleUrlNormal);
            poKmlStyleMap->Consume(poKmlPairNormal);

            PairPtr poKmlPairHighlight = kmldom::Pair::Make();
            KeyPtr poKmlKeyHighlight = kmldom::Key::Make();
            poKmlKeyHighlight->Consume(kmldom::Key::CreateEnumField(kmldom::kmlSTYLESTATE_HIGHLIGHT));
            poKmlPairHighlight->Consume(poKmlKeyHighlight);
            StyleUrlPtr poKmlStyleUrlHighlight = kmldom::StyleUrl::Make();
            poKmlStyleUrlHighlight->Consume(kmldom::Field::Create(
                kmldom::Type_value,
                CPLSPrintf("#%s_highlight", osStyleName.c_str())));
            poKmlPairHighlight->Consume(poKmlStyleUrlHighlight);
            poKmlStyleMap->Consume(poKmlPairHighlight);

            /***** add the style to the container *****/
            DocumentPtr poKmlDocument = std::static_pointer_cast<kmldom::Document>(poKmlContainer);
            poKmlDocument->Consume(poKmlStyleMap);
        }
    }
}

/******************************************************************************
 Function to add a ListStyle and select it to a container.
******************************************************************************/

void createkmlliststyle(const char *pszBaseName,
                        elementPtr poKmlLayerContainer,
                        DocumentPtr poKmlDocument,
                        const CPLString &osListStyleType,
                        const CPLString &osListStyleIconHref)
{
    if (!osListStyleType.empty() || !osListStyleIconHref.empty())
    {
        StylePtr poKmlStyle = kmldom::Style::Make();

        const char *pszStyleName = CPLSPrintf(
            "%s_liststyle", OGRLIBKMLGetSanitizedNCName(pszBaseName).c_str());
        poKmlStyle->Consume(kmldom::Field::Create(kmldom::Type_id, pszStyleName));

        ListItemTypePtr poKmlListItemType = kmldom::ListItemType::Make();
        ListStylePtr poKmlListStyle = kmldom::ListStyle::Make();

        poKmlStyle->Consume(poKmlListItemType);
        if (!osListStyleType.empty())
        {
            if (EQUAL(osListStyleType, "check"))
                poKmlListStyle->Consume(kmldom::ListItemType::CreateEnumField(kmldom::kmlLISTITEMTYPE_CHECK));
            else if (EQUAL(osListStyleType, "radioFolder"))
                poKmlListStyle->Consume(kmldom::ListItemType::CreateEnumField(kmldom::kmlLISTITEMTYPE_RADIOFOLDER));
            else if (EQUAL(osListStyleType, "checkOffOnly"))
                poKmlListStyle->Consume(kmldom::ListItemType::CreateEnumField(kmldom::kmlLISTITEMTYPE_CHECKOFFONLY));
            else if (EQUAL(osListStyleType, "checkHideChildren"))
                poKmlListStyle->Consume(kmldom::ListItemType::CreateEnumField(kmldom::kmlLISTITEMTYPE_CHECKHIDECHILDREN));
            else
            {
                CPLError(CE_Warning, CPLE_AppDefined,
                         "Invalid value for list style type: %s. "
                         "Defaulting to Check",
                         osListStyleType.c_str());
                poKmlListStyle->Consume(kmldom::ListItemType::CreateEnumField(kmldom::kmlLISTITEMTYPE_CHECK));
            }
        }

        if (!osListStyleIconHref.empty())
        {
            ItemIconPtr poItemIcon = kmldom::ItemIcon::Make();
            kmldom::HrefPtr poHref = kmldom::Href::Make();
            poHref->Consume(
                kmldom::Field::Create(kmldom::Type_Href, osListStyleIconHref.c_str()));
            poItemIcon->Consume(poHref);
            poKmlListStyle->Consume(poItemIcon);
        }

        poKmlDocument->Consume(poKmlStyle);
        StyleUrlPtr styleUrl = kmldom::StyleUrl::Make();
        styleUrl->Consume(kmldom::Field::Create(
            kmldom::Type_value, pszStyleName));
        poKmlLayerContainer->Consume(styleUrl);
    }
}
