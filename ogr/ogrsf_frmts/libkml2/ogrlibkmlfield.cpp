/******************************************************************************
 *
 * Project:  KML Translator
 * Purpose:  Implements OGRLIBKMLDriver
 * Author:   Brian Case, rush at winkey dot org
 *
 ******************************************************************************
 * Copyright (c) 2010, Brian Case
 * Copyright (c) 2010-2014, Even Rouault <even dot rouault at spatialys.com>
 *
 * SPDX-License-Identifier: MIT
 *****************************************************************************/

#include "libkml_headers.h"
#include "ogrlibkmlfield.h"

#include <set>
#include <string>

#include "ogr_feature.h"
#include "ogr_p.h"
#include "ogrsf_frmts.h"

using kmldom::CameraPtr;
using kmldom::DataPtr;
using kmldom::elementPtr;
using kmldom::ExtendedDataPtr;
using kmldom::ExtrudePtr;
using kmldom::featurePtr;
using kmldom::GroundOverlayPtr;
using kmldom::GxMultiTrackPtr;
using kmldom::GxTimeSpanPtr;
using kmldom::GxTimeStampPtr;
using kmldom::GxTrackPtr;
using kmldom::IconPtr;
using kmldom::LineStringPtr;
using kmldom::MultiGeometryPtr;
using kmldom::PlacemarkPtr;
using kmldom::PointPtr;
using kmldom::PolygonPtr;
using kmldom::SchemaDataPtr;
using kmldom::SchemaPtr;
using kmldom::SimpleDataPtr;
using kmldom::SimpleFieldPtr;
using kmldom::SnippetPtr;
using kmldom::TessellatePtr;
using kmldom::TimeSpanPtr;
using kmldom::TimeStampPtr;

static void ogr2altitudemode_rec(const elementPtr poKmlGeometry,
                                 int iAltitudeMode, int isGX)
{
    elementPtr altitudeMode = nullptr;

    if (!isGX)
    {
        altitudeMode = kmldom::AltitudeMode::Make();
        altitudeMode->Consume(
            kmldom::AltitudeMode::CreateEnumField(iAltitudeMode));
    }
    else
    {
        altitudeMode = kmldom::GxAltitudeMode::Make();
        altitudeMode->Consume(kmldom::GxAltitudeMode::CreateEnumField(iAltitudeMode));
    }

    switch (poKmlGeometry->Type())
    {
        case kmldom::Type_Point:
        case kmldom::Type_LineString:
        case kmldom::Type_Polygon:
        {
            poKmlGeometry->Consume(altitudeMode);

            break;
        }
        case kmldom::Type_LinearRing:
        {
            break;
        }
        case kmldom::Type_MultiGeometry:
        {
            MultiGeometryPtr poKmlMultiGeometry =
                std::static_pointer_cast<kmldom::MultiGeometry>(poKmlGeometry);

            const size_t nGeom = poKmlMultiGeometry->get_Geometry_array_size();
            for (size_t i = 0; i < nGeom; i++)
            {
                poKmlMultiGeometry->get_Geometry_array_at(i)->Consume(altitudeMode);
            }

            break;
        }
        default:
        {
            break;
        }
    }
}

static void ogr2extrude_rec(bool bExtrude, const elementPtr poKmlGeometry)
{
    kmldom::ExtrudePtr extrude = kmldom::Extrude::Make();
    extrude->Consume(kmldom::Extrude::CreateEnumField(bExtrude));

    switch (poKmlGeometry->Type())
    {
        case kmldom::Type_Point:
        case kmldom::Type_LineString:
        case kmldom::Type_Polygon:
        {
            poKmlGeometry->Consume(extrude);
            break;
        }
        case kmldom::Type_LinearRing:
        {
            break;
        }
        case kmldom::Type_MultiGeometry:
        {
            MultiGeometryPtr poKmlMultiGeometry =
                std::static_pointer_cast<kmldom::MultiGeometry>(poKmlGeometry);

            const size_t nGeom = poKmlMultiGeometry->get_Geometry_array_size();
            for (size_t i = 0; i < nGeom; i++)
            {
                poKmlMultiGeometry->get_Geometry_array_at(i)->Consume(extrude);
            }
            break;
        }
        default:
        {
            break;
        }
    }
}

static void ogr2tessellate_rec(bool bTessellate,
                               const elementPtr poKmlGeometry)
{
    kmldom::TessellatePtr poKmlTessellate = kmldom::Tessellate::Make();
    poKmlTessellate->Consume(kmldom::Tessellate::CreateEnumField(bTessellate));

    switch (poKmlGeometry->Type())
    {
        case kmldom::Type_Point:
        {
            break;
        }
        case kmldom::Type_LineString:
        case kmldom::Type_LinearRing:
        case kmldom::Type_Polygon:
        {
            poKmlGeometry->Consume(poKmlTessellate);
            break;
        }
        case kmldom::Type_MultiGeometry:
        {
            MultiGeometryPtr const poKmlMultiGeometry =
                std::static_pointer_cast<kmldom::MultiGeometry>(poKmlGeometry);

            const size_t nGeom = poKmlMultiGeometry->get_Geometry_array_size();
            for (size_t i = 0; i < nGeom; i++)
            {
                poKmlMultiGeometry->get_Geometry_array_at(i)->Consume(poKmlTessellate);
            }

            break;
        }
        default:
        {
            break;
        }
    }
}

/************************************************************************/
/*                    OGRLIBKMLSanitizeUTF8String()                     */
/************************************************************************/

static char *OGRLIBKMLSanitizeUTF8String(const char *pszString)
{
    if (!CPLIsUTF8(pszString, -1) &&
        CPLTestBool(CPLGetConfigOption("OGR_FORCE_ASCII", "YES")))
    {
        static bool bFirstTime = true;
        if (bFirstTime)
        {
            bFirstTime = false;
            CPLError(
                CE_Warning, CPLE_AppDefined,
                "%s is not a valid UTF-8 string. Forcing it to ASCII.  "
                "If you still want the original string and change the XML file "
                "encoding afterwards, you can define OGR_FORCE_ASCII=NO as "
                "  configuration option.  This warning won't be issued anymore",
                pszString);
        }
        else
        {
            CPLDebug("OGR",
                     "%s is not a valid UTF-8 string. Forcing it to ASCII",
                     pszString);
        }
        return CPLForceToASCII(pszString, -1, '?');
    }

    return CPLStrdup(pszString);
}

/******************************************************************************
                      OGRLIBKMLSaniti
*******************************************************************************
 Function to output ogr fields in kml.

 Args:
        poOgrFeat       pointer to the feature the field is in
        poOgrLayer      pointer to the layer the feature is in
        poKmlFactory    pointer to the libkml dom factory
        poKmlPlacemark  pointer to the placemark to add to

 Returns:
        nothing

 env vars:
  LIBKML_TIMESTAMP_FIELD         default: OFTDate or OFTDateTime named timestamp
  LIBKML_TIMESPAN_BEGIN_FIELD    default: OFTDate or OFTDateTime named begin
  LIBKML_TIMESPAN_END_FIELD      default: OFTDate or OFTDateTime named end
  LIBKML_DESCRIPTION_FIELD       default: none
  LIBKML_NAME_FIELD              default: OFTString field named name

******************************************************************************/

void field2kml(OGRFeature *poOgrFeat, OGRLIBKMLLayer *poOgrLayer,
               kmldom::elementPtr poKmlFeature, int bUseSimpleFieldIn,
               const fieldconfig &oFC)
{
    const bool bUseSimpleField = CPL_TO_BOOL(bUseSimpleFieldIn);
    SchemaDataPtr poKmlSchemaData = nullptr;
    if (bUseSimpleField)
    {
        poKmlSchemaData = kmldom::SchemaData::Make();
        SchemaPtr poKmlSchema = poOgrLayer->GetKmlSchema();

        /***** set the url to the schema *****/
        if (poKmlSchema && poKmlSchema->has_id())
        {
            std::string oKmlSchemaID = poKmlSchema->get_id();
            std::string oKmlSchemaURL = "#";
            oKmlSchemaURL.append(oKmlSchemaID);

            poKmlSchemaData->Consume(kmldom::Field::Create(kmldom::Type_schemaUrl,
                oKmlSchemaURL));
        }
    }

    TimeSpanPtr poKmlTimeSpan = nullptr;

    const int nFields = poOgrFeat->GetFieldCount();
    int iSkip1 = -1;
    int iSkip2 = -1;
    int iAltitudeMode = kmldom::kmlALTITUDEMODE_CLAMPTOGROUND;
    int isGX = false;

    ExtendedDataPtr poKmlExtendedData = nullptr;

    for (int i = 0; i < nFields; i++)
    {
        /***** If the field is set to skip, do so *****/
        if (i == iSkip1 || i == iSkip2)
            continue;

        /***** If the field isn't set just bail now *****/
        if (!poOgrFeat->IsFieldSetAndNotNull(i))
            continue;

        const OGRFieldDefn *poOgrFieldDef = poOgrFeat->GetFieldDefnRef(i);
        const OGRFieldType type = poOgrFieldDef->GetType();
        const char *name = poOgrFieldDef->GetNameRef();

        SimpleDataPtr poKmlSimpleData = nullptr;
        DataPtr poKmlData = nullptr;
        OGRField sFieldDT;

        // TODO(schwehr): Refactor to get rid of gotos.
        switch (type)
        {
            case OFTString:  //     String of ASCII chars
            {
                char *const pszUTF8String =
                    OGRLIBKMLSanitizeUTF8String(poOgrFeat->GetFieldAsString(i));
                if (pszUTF8String[0] == '\0')
                {
                    CPLFree(pszUTF8String);
                    continue;
                }

                /***** id *****/
                if (EQUAL(name, oFC.idfield))
                {
                    poKmlFeature->Consume(kmldom::Field::Create(kmldom::Type_id, pszUTF8String));
                    CPLFree(pszUTF8String);
                    continue;
                }
                /***** name *****/
                if (EQUAL(name, oFC.namefield))
                {
                    poKmlFeature->Consume(kmldom::Field::Create(kmldom::Type_name, pszUTF8String));
                    CPLFree(pszUTF8String);
                    continue;
                }
                /***** description *****/
                else if (EQUAL(name, oFC.descfield))
                {
                    kmldom::DescriptionPtr poKmlDescription =
                        kmldom::Description::Make();
                    poKmlDescription->Consume(kmldom::Field::Create(
                        kmldom::Type_value, pszUTF8String));
                    poKmlFeature->Consume(poKmlDescription);
                    CPLFree(pszUTF8String);
                    continue;
                }
                /***** altitudemode *****/
                else if (EQUAL(name, oFC.altitudeModefield))
                {
                    const char *pszAltitudeMode = pszUTF8String;

                    iAltitudeMode =
                        kmlAltitudeModeFromString(pszAltitudeMode, isGX);

                    if (poKmlFeature->Type() == kmldom::Type_Placemark)
                    {
                        PlacemarkPtr const poKmlPlacemark =
                            std::static_pointer_cast<kmldom::Placemark>(poKmlFeature);
                        if (poKmlPlacemark->has_LinearRing())
                        {
                            ogr2altitudemode_rec(
                                poKmlPlacemark->get_LinearRing(), iAltitudeMode,
                                                 isGX);
                        }
                        else if (poKmlPlacemark->has_LineString())
                        {
                            ogr2altitudemode_rec(
                                poKmlPlacemark->get_LineString(), iAltitudeMode,
                                isGX);
                        }
                        else if (poKmlPlacemark->has_MultiGeometry())
                        {
                            ogr2altitudemode_rec(
                                poKmlPlacemark->get_MultiGeometry(),
                                iAltitudeMode, isGX);
                        }
                        else if (poKmlPlacemark->has_Point())
                        {
                            ogr2altitudemode_rec(poKmlPlacemark->get_Point(),
                                                 iAltitudeMode, isGX);
                        }
                        else if (poKmlPlacemark->has_Polygon())
                        {
                            ogr2altitudemode_rec(poKmlPlacemark->get_Polygon(),
                                                 iAltitudeMode, isGX);
                        }
                    }

                    CPLFree(pszUTF8String);

                    continue;
                }
                /***** timestamp *****/
                else if (EQUAL(name, oFC.tsfield))
                {
                    TimeStampPtr poKmlTimeStamp = kmldom::TimeStamp::Make();
                    kmldom::WhenPtr When = kmldom::When::Make();
                    When->Consume(kmldom::Field::Create(kmldom::Type_value,
                                                        pszUTF8String));
                    poKmlTimeStamp->Consume(When);
                    poKmlFeature->Consume(poKmlTimeStamp);

                    CPLFree(pszUTF8String);

                    continue;
                }
                /***** begin *****/
                if (EQUAL(name, oFC.beginfield))
                {
                    if (!poKmlTimeSpan)
                    {
                        poKmlTimeSpan = kmldom::TimeSpan::Make();
                    }

                    kmldom::BeginPtr poKmlBegin = kmldom::Begin::Make();
                    poKmlBegin->Consume(kmldom::Field::Create(
                        kmldom::Type_value, pszUTF8String));
                    poKmlTimeSpan->Consume(poKmlBegin); 
                    poKmlFeature->Consume(poKmlTimeSpan);

                    CPLFree(pszUTF8String);

                    continue;
                }
                /***** end *****/
                else if (EQUAL(name, oFC.endfield))
                {
                    if (!poKmlTimeSpan)
                    {
                        poKmlTimeSpan = kmldom::TimeSpan::Make();
                    }

                    kmldom::EndPtr poKmlEnd = kmldom::End::Make();
                    poKmlEnd->Consume(kmldom::Field::Create(
                        kmldom::Type_value, pszUTF8String));
                    poKmlTimeSpan->Consume(poKmlEnd); 

                    CPLFree(pszUTF8String);

                    continue;
                }
                /***** snippet *****/
                else if (EQUAL(name, oFC.snippetfield))
                {
                    SnippetPtr snippet = kmldom::Snippet::Make();
                    kmldom::TextPtr pszText = kmldom::Text::Make();
                    pszText->Consume(kmldom::Field::Create(kmldom::Type_value,
                                                           pszUTF8String));
                    snippet->Consume(pszText);
                    poKmlFeature->Consume(snippet);

                    CPLFree(pszUTF8String);

                    continue;
                }
                /***** other special fields *****/
                else if (EQUAL(name, oFC.iconfield) ||
                         EQUAL(name, oFC.modelfield) ||
                         EQUAL(name, oFC.networklinkfield) ||
                         EQUAL(name, oFC.networklink_refreshMode_field) ||
                         EQUAL(name, oFC.networklink_viewRefreshMode_field) ||
                         EQUAL(name, oFC.networklink_viewFormat_field) ||
                         EQUAL(name, oFC.networklink_httpQuery_field) ||
                         EQUAL(name, oFC.camera_altitudemode_field) ||
                         EQUAL(name, oFC.photooverlayfield) ||
                         EQUAL(name, oFC.photooverlay_shape_field) ||
                         EQUAL(name, oFC.imagepyramid_gridorigin_field))
                {
                    CPLFree(pszUTF8String);

                    continue;
                }

                /***** other *****/

                kmldom::FieldPtr fName = kmldom::Field::Create(kmldom::Type_name, name);
                kmldom::FieldPtr fValue =
                    kmldom::Field::Create(kmldom::Type_value, pszUTF8String);

                if (bUseSimpleField)
                {
                    poKmlSimpleData = kmldom::SimpleData::Make();
                    poKmlSimpleData->Consume(fName);
                    poKmlSimpleData->Consume(fValue);
                }
                else
                {
                    poKmlData = kmldom::Data::Make();
                    poKmlData->Consume(fName);
                    poKmlData->Consume(fValue);
                }

                CPLFree(pszUTF8String);

                break;
            }

            // This code checks if there's a OFTTime field with the same name
            // that could be used to compose a DateTime. Not sure this is really
            // supported in OGR data model to have 2 fields with same name.
            case OFTDate:  //   Date
            {
                memcpy(&sFieldDT, poOgrFeat->GetRawFieldRef(i),
                       sizeof(OGRField));

                for (int iTimeField = i + 1; iTimeField < nFields; iTimeField++)
                {
                    if (iTimeField == iSkip1 || iTimeField == iSkip2)
                        continue;

                    const OGRFieldDefn *poOgrFieldDef2 =
                        poOgrFeat->GetFieldDefnRef(i);
                    const OGRFieldType type2 = poOgrFieldDef2->GetType();
                    const char *name2 = poOgrFieldDef2->GetNameRef();

                    if (EQUAL(name2, name) && type2 == OFTTime &&
                        (EQUAL(name, oFC.tsfield) ||
                         EQUAL(name, oFC.beginfield) ||
                         EQUAL(name, oFC.endfield)))
                    {
                        const OGRField *const psField2 =
                            poOgrFeat->GetRawFieldRef(iTimeField);
                        sFieldDT.Date.Hour = psField2->Date.Hour;
                        sFieldDT.Date.Minute = psField2->Date.Minute;
                        sFieldDT.Date.Second = psField2->Date.Second;
                        sFieldDT.Date.TZFlag = psField2->Date.TZFlag;

                        if (0 > iSkip1)
                            iSkip1 = iTimeField;
                        else
                            iSkip2 = iTimeField;
                    }
                }

                goto Do_DateTime;
            }

            // This code checks if there's a OFTTime field with the same name
            // that could be used to compose a DateTime. Not sure this is really
            // supported in OGR data model to have 2 fields with same name.
            case OFTTime:  //   Time
            {
                memcpy(&sFieldDT, poOgrFeat->GetRawFieldRef(i),
                       sizeof(OGRField));

                for (int iTimeField = i + 1; iTimeField < nFields; iTimeField++)
                {
                    if (iTimeField == iSkip1 || iTimeField == iSkip2)
                        continue;

                    const OGRFieldDefn *const poOgrFieldDef2 =
                        poOgrFeat->GetFieldDefnRef(i);
                    OGRFieldType type2 = poOgrFieldDef2->GetType();
                    const char *const name2 = poOgrFieldDef2->GetNameRef();

                    if (EQUAL(name2, name) && type2 == OFTDate &&
                        (EQUAL(name, oFC.tsfield) ||
                         EQUAL(name, oFC.beginfield) ||
                         EQUAL(name, oFC.endfield)))
                    {
                        const OGRField *psField2 =
                            poOgrFeat->GetRawFieldRef(iTimeField);
                        sFieldDT.Date.Year = psField2->Date.Year;
                        sFieldDT.Date.Month = psField2->Date.Month;
                        sFieldDT.Date.Day = psField2->Date.Day;

                        if (0 > iSkip1)
                            iSkip1 = iTimeField;
                        else
                            iSkip2 = iTimeField;
                    }
                }

                goto Do_DateTime;
            }

            case OFTDateTime:  //  Date and Time
            {
                memcpy(&sFieldDT, poOgrFeat->GetRawFieldRef(i),
                       sizeof(OGRField));

            Do_DateTime:
                /***** timestamp *****/
                if (EQUAL(name, oFC.tsfield))
                {
                    char *const timebuf = OGRGetXMLDateTime(&sFieldDT);

                    TimeStampPtr poKmlTimeStamp = kmldom::TimeStamp::Make();
                    kmldom::WhenPtr When = kmldom::When::Make();
                    When->Consume(
                        kmldom::Field::Create(kmldom::Type_value, timebuf));
                    poKmlTimeStamp->Consume(When);
                    poKmlFeature->Consume(poKmlTimeStamp);
                    CPLFree(timebuf);

                    continue;
                }

                /***** begin *****/
                if (EQUAL(name, oFC.beginfield))
                {
                    char *const timebuf = OGRGetXMLDateTime(&sFieldDT);

                    if (!poKmlTimeSpan)
                    {
                        poKmlTimeSpan = kmldom::TimeSpan::Make();
                    }

                    kmldom::BeginPtr poKmlBegin = kmldom::Begin::Make();
                    poKmlBegin->Consume(
                        kmldom::Field::Create(kmldom::Type_value, timebuf));
                    poKmlTimeSpan->Consume(poKmlBegin);
                    poKmlFeature->Consume(poKmlTimeSpan);
                    CPLFree(timebuf);

                    continue;
                }

                /***** end *****/
                else if (EQUAL(name, oFC.endfield))
                {
                    char *const timebuf = OGRGetXMLDateTime(&sFieldDT);

                    if (!poKmlTimeSpan)
                    {
                        poKmlTimeSpan = kmldom::TimeSpan::Make();
                    }

                    kmldom::EndPtr poKmlEnd = kmldom::End::Make();
                    poKmlEnd->Consume(
                        kmldom::Field::Create(kmldom::Type_value, timebuf));
                    poKmlTimeSpan->Consume(poKmlEnd);
                    poKmlFeature->Consume(poKmlTimeSpan);
                    CPLFree(timebuf);

                    continue;
                }

                /***** other *****/
                const char *pszVal =
                    type == OFTDateTime
                        ? poOgrFeat->GetFieldAsISO8601DateTime(i, nullptr)
                        : poOgrFeat->GetFieldAsString(i);

                kmldom::FieldPtr fName =
                    kmldom::Field::Create(kmldom::Type_name, name);
                kmldom::FieldPtr fValue =
                    kmldom::Field::Create(kmldom::Type_value, pszVal);

                if (bUseSimpleField)
                {
                    poKmlSimpleData = kmldom::SimpleData::Make();
                    poKmlSimpleData->Consume(fName);
                    poKmlSimpleData->Consume(fValue);
                }
                else
                {
                    poKmlData = kmldom::Data::Make();
                    poKmlData->Consume(fName);
                    kmldom::ValuePtr poKmlValue = kmldom::Value::Make();
                    poKmlValue->Consume(fValue);
                    poKmlData->Consume(poKmlValue);
                }

                break;
            }

            case OFTInteger:  //    Simple 32bit integer
            {
                /***** extrude *****/
                if (EQUAL(name, oFC.extrudefield))
                {
                    if (poKmlFeature->Type() == kmldom::Type_Placemark)
                    {
                        PlacemarkPtr poKmlPlacemark = std::static_pointer_cast<kmldom::Placemark>(poKmlFeature);
                        if ((poKmlPlacemark->has_LinearRing() ||
                                 poKmlPlacemark->has_LineString() ||
                                 poKmlPlacemark->has_MultiGeometry() ||
                                 poKmlPlacemark->has_Point() ||
                                 poKmlPlacemark->has_Polygon()
                            ) &&
                            -1 < poOgrFeat->GetFieldAsInteger(i))
                        {
                            const int iExtrude =
                                poOgrFeat->GetFieldAsInteger(i);
                            if (iExtrude && !isGX &&
                                iAltitudeMode ==
                                    kmldom::kmlALTITUDEMODE_CLAMPTOGROUND &&
                                CPLTestBool(CPLGetConfigOption(
                                    "LIBKML_STRICT_COMPLIANCE", "TRUE")))
                            {
                                CPLError(CE_Warning, CPLE_NotSupported,
                                         "altitudeMode=clampToGround "
                                         "unsupported with "
                                         "extrude=1");
                            }
                            else
                            {
                                elementPtr poKmlGeometry = nullptr;
                                if (poKmlPlacemark->has_LinearRing())
                                {
                                    poKmlGeometry =
                                        poKmlPlacemark->get_LinearRing();
                                }
                                else if (poKmlPlacemark->has_LineString())
                                {
                                    poKmlGeometry =
                                        poKmlPlacemark->get_LineString();
                                }
                                else if (poKmlPlacemark->has_MultiGeometry())
                                {
                                    poKmlGeometry =
                                        poKmlPlacemark->get_MultiGeometry();
                                }
                                else if (poKmlPlacemark->has_Point()) {
                                    poKmlGeometry = poKmlPlacemark->get_Point();
                                }
                                else if (poKmlPlacemark->has_Polygon())
                                {
                                    poKmlGeometry =
                                        poKmlPlacemark->get_Polygon();
                                }

                                ogr2extrude_rec(CPL_TO_BOOL(iExtrude),
                                                poKmlGeometry);
                            }
                        }
                    }
                    continue;
                }

                /***** tessellate *****/
                if (EQUAL(name, oFC.tessellatefield))
                {
                    if (poKmlFeature->Type() ==kmldom::Type_Placemark)
                    {
                        PlacemarkPtr poKmlPlacemark = std::static_pointer_cast<kmldom::Placemark>(poKmlFeature);
                        if ((poKmlPlacemark->has_LinearRing() ||
                               poKmlPlacemark->has_LineString() ||
                               poKmlPlacemark->has_MultiGeometry() ||
                               poKmlPlacemark->has_Point() ||
                               poKmlPlacemark->has_Polygon()
                            ) &&
                            -1 < poOgrFeat->GetFieldAsInteger(i))
                        {
                            const int iTessellate =
                                poOgrFeat->GetFieldAsInteger(i);
                            if (iTessellate &&
                                !(!isGX &&
                                  static_cast<kmldom::kmlAltitudeMode>(
                                      iAltitudeMode) ==
                                      kmldom::kmlALTITUDEMODE_CLAMPTOGROUND) &&
                                !(isGX &&
                                  static_cast<kmldom::gxAltitudeMode>(
                                      iAltitudeMode) ==
                                      kmldom::
                                          gxALTITUDEMODE_CLAMPTOSEAFLOOR) &&
                                CPLTestBool(CPLGetConfigOption(
                                    "LIBKML_STRICT_COMPLIANCE", "TRUE")))
                            {
                                CPLError(CE_Warning, CPLE_NotSupported,
                                         "altitudeMode!=clampToGround && "
                                         "altitudeMode!=clampToSeaFloor "
                                         "unsupported with tessellate=1");
                            }
                            else
                            {
                                elementPtr poKmlGeometry = nullptr;
                                if (poKmlPlacemark->has_LinearRing())
                                {
                                    poKmlGeometry =
                                        poKmlPlacemark->get_LinearRing();
                                }
                                else if (poKmlPlacemark->has_LineString())
                                {
                                    poKmlGeometry =
                                        poKmlPlacemark->get_LineString();
                                }
                                else if (poKmlPlacemark->has_MultiGeometry())
                                {
                                    poKmlGeometry =
                                        poKmlPlacemark->get_MultiGeometry();
                                }
                                else if (poKmlPlacemark->has_Point())
                                {
                                    poKmlGeometry = poKmlPlacemark->get_Point();
                                }
                                else if (poKmlPlacemark->has_Polygon())
                                {
                                    poKmlGeometry =
                                        poKmlPlacemark->get_Polygon();
                                }

                                ogr2tessellate_rec(CPL_TO_BOOL(iTessellate),
                                                   poKmlGeometry);
                                if (!isGX &&
                                    iAltitudeMode ==
                                        kmldom::kmlALTITUDEMODE_CLAMPTOGROUND)
                                    ogr2altitudemode_rec(poKmlGeometry,
                                                         iAltitudeMode, isGX);
                            }
                        }
                    }

                    continue;
                }

                /***** visibility *****/
                if (EQUAL(name, oFC.visibilityfield))
                {
                    if (-1 < poOgrFeat->GetFieldAsInteger(i))
                    {
                        kmldom::VisibilityPtr visibility =
                            kmldom::Visibility::Make();
                        visibility->Consume(kmldom::Visibility::CreateEnumField(
                            CPL_TO_BOOL(poOgrFeat->GetFieldAsInteger(i))));
                        poKmlFeature->Consume(visibility);
                    }

                    continue;
                }
                /***** other special fields *****/
                else if (EQUAL(name, oFC.drawOrderfield) ||
                         EQUAL(name, oFC.networklink_refreshvisibility_field) ||
                         EQUAL(name, oFC.networklink_flytoview_field) ||
                         EQUAL(name, oFC.networklink_refreshInterval_field) ||
                         EQUAL(name, oFC.networklink_viewRefreshMode_field) ||
                         EQUAL(name, oFC.networklink_viewRefreshTime_field) ||
                         EQUAL(name, oFC.imagepyramid_tilesize_field) ||
                         EQUAL(name, oFC.imagepyramid_maxwidth_field) ||
                         EQUAL(name, oFC.imagepyramid_maxheight_field))
                {
                    continue;
                }

                /***** other *****/
                const char *value =
                    poOgrFieldDef->GetSubType() == OFSTBoolean
                        ? (poOgrFeat->GetFieldAsInteger(i) ? "true" : "false")
                        : poOgrFeat->GetFieldAsString(i);

                kmldom::FieldPtr fName =
                    kmldom::Field::Create(kmldom::Type_name, name);

                if (bUseSimpleField)
                {
                    poKmlSimpleData = kmldom::SimpleData::Make();
                    poKmlSimpleData->Consume(fName);
                    poKmlSimpleData->Consume(kmldom::Field::Create(kmldom::Type_value, value));
                }
                else
                {
                    poKmlData = kmldom::Data::Make();
                    poKmlData->Consume(fName);
                    kmldom::ValuePtr fValue = kmldom::Value::Make();
                    fValue->Consume(
                        kmldom::Field::Create(kmldom::Type_value, value));
                    poKmlData->Consume(fValue);
                }

                break;
            }

            case OFTReal:  //   Double Precision floating point
            {
                if (EQUAL(name, oFC.headingfield) ||
                    EQUAL(name, oFC.tiltfield) || EQUAL(name, oFC.rollfield) ||
                    EQUAL(name, oFC.scalexfield) ||
                    EQUAL(name, oFC.scaleyfield) ||
                    EQUAL(name, oFC.scalezfield) ||
                    EQUAL(name, oFC.networklink_refreshInterval_field) ||
                    EQUAL(name, oFC.networklink_viewRefreshMode_field) ||
                    EQUAL(name, oFC.networklink_viewRefreshTime_field) ||
                    EQUAL(name, oFC.networklink_viewBoundScale_field) ||
                    EQUAL(name, oFC.camera_longitude_field) ||
                    EQUAL(name, oFC.camera_latitude_field) ||
                    EQUAL(name, oFC.camera_altitude_field) ||
                    EQUAL(name, oFC.leftfovfield) ||
                    EQUAL(name, oFC.rightfovfield) ||
                    EQUAL(name, oFC.bottomfovfield) ||
                    EQUAL(name, oFC.topfovfield) ||
                    EQUAL(name, oFC.nearfield) ||
                    EQUAL(name, oFC.camera_altitude_field))
                {
                    continue;
                }

                char *pszStr = CPLStrdup(poOgrFeat->GetFieldAsString(i));

                kmldom::FieldPtr fName =
                    kmldom::Field::Create(kmldom::Type_name, pszStr);

                if (bUseSimpleField)
                {
                    poKmlSimpleData = kmldom::SimpleData::Make();
                    poKmlSimpleData->Consume(fName);
                    poKmlSimpleData->Consume(
                        kmldom::Field::Create(kmldom::Type_value, pszStr));
                }
                else
                {
                    poKmlData = kmldom::Data::Make();
                    poKmlData->Consume(fName);
                    kmldom::ValuePtr fValue = kmldom::Value::Make();
                    fValue->Consume(
                        kmldom::Field::Create(kmldom::Type_value, pszStr));
                    poKmlData->Consume(fValue);
                }

                CPLFree(pszStr);

                break;
            }

            case OFTStringList:      //     Array of strings
            case OFTIntegerList:     //    List of 32bit integers
            case OFTRealList:        //    List of doubles
            case OFTBinary:          //     Raw Binary data
            case OFTWideStringList:  //     deprecated
            default:

                /***** other *****/
                kmldom::FieldPtr fName =
                    kmldom::Field::Create(kmldom::Type_name, name);

                if (bUseSimpleField)
                {
                    poKmlSimpleData = kmldom::SimpleData::Make();
                    poKmlSimpleData->Consume(fName);
                    poKmlSimpleData->Consume(kmldom::Field::Create(
                        kmldom::Type_value, i));
                }
                else
                {
                    poKmlData = kmldom::Data::Make();
                    poKmlData->Consume(fName);
                    kmldom::ValuePtr fValue = kmldom::Value::Make();
                    fValue->Consume(kmldom::Field::Create(
                        kmldom::Type_value, i));
                    poKmlData->Consume(fValue);
                }
                
                break;
        }

        if (poKmlSimpleData)
        {
            poKmlSchemaData->Consume(poKmlSimpleData);
        }
        else if (poKmlData)
        {
            if (!poKmlExtendedData)
                poKmlExtendedData = kmldom::ExtendedData::Make();
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wnull-dereference"
#endif
            poKmlExtendedData->Consume(poKmlData);
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
        }
    }

    // Do not add it to the placemark unless there is data.
    if (bUseSimpleField && poKmlSchemaData->get_SimpleData_array_size() > 0)
    {
        poKmlExtendedData = kmldom::ExtendedData::Make();
        poKmlExtendedData->Consume(poKmlSchemaData);
    }
    if (poKmlExtendedData)
    {
        poKmlFeature->Consume(poKmlExtendedData);
    }
}

/******************************************************************************
 Recursive function to read altitude mode from the geometry.
******************************************************************************/

static bool kml2altitudemode_rec(elementPtr poKmlGeometry, elementPtr pnAltitudeMode,
                                 int *pbIsGX)
{
    switch (poKmlGeometry->Type())
    {
        case kmldom::Type_Point:
        {
            PointPtr poKmlPoint = std::static_pointer_cast<kmldom::Point>(poKmlGeometry);

            if (poKmlPoint->has_AltitudeMode())
            {
                pnAltitudeMode = poKmlPoint->get_AltitudeMode();
                return true;
            }
            else if (poKmlPoint->has_GxAltitudeMode())
            {
                pnAltitudeMode = poKmlPoint->get_GxAltitudeMode();
                *pbIsGX = true;
                return true;
            }

            break;
        }
        case kmldom::Type_LineString:
        {
            LineStringPtr poKmlLineString = std::static_pointer_cast<kmldom::LineString>(poKmlGeometry);

            if (poKmlLineString->has_AltitudeMode())
            {
                pnAltitudeMode = poKmlLineString->get_AltitudeMode();
                return true;
            }
            else if (poKmlLineString->has_GxAltitudeMode())
            {
                pnAltitudeMode = poKmlLineString->get_GxAltitudeMode();
                *pbIsGX = true;
                return true;
            }
            break;
        }
        case kmldom::Type_LinearRing:
        {
            break;
        }
        case kmldom::Type_Polygon:
        {
            PolygonPtr poKmlPolygon = std::static_pointer_cast<kmldom::Polygon>(poKmlGeometry);

            if (poKmlPolygon->has_AltitudeMode())
            {
                pnAltitudeMode = poKmlPolygon->get_AltitudeMode();
                return true;
            }
            else if (poKmlPolygon->has_GxAltitudeMode())
            {
                pnAltitudeMode = poKmlPolygon->get_GxAltitudeMode();
                *pbIsGX = true;
                return true;
            }

            break;
        }
        case kmldom::Type_MultiGeometry:
        {
            MultiGeometryPtr poKmlMultiGeometry =
                std::static_pointer_cast<kmldom::MultiGeometry>(poKmlGeometry);

            const size_t nGeom = poKmlMultiGeometry->get_Geometry_array_size();
            for (size_t i = 0; i < nGeom; i++)
            {
                if (kml2altitudemode_rec(
                        poKmlMultiGeometry->get_Geometry_array_at(i),
                        pnAltitudeMode, pbIsGX))
                    return true;
            }

            break;
        }
        default:
        {
            break;
        }
    }

    return false;
}

/******************************************************************************
 Recursive function to read extrude from the geometry.
******************************************************************************/

static bool kml2extrude_rec(elementPtr poKmlGeometry, ExtrudePtr pbExtrude)
{
    switch (poKmlGeometry->Type())
    {
        case kmldom::Type_Point:
        {
            PointPtr poKmlPoint = std::static_pointer_cast <kmldom::Point>(poKmlGeometry);

            if (poKmlPoint->has_Extrude())
            {
                pbExtrude = poKmlPoint->get_Extrude();
                return true;
            }

            break;
        }
        case kmldom::Type_LineString:
        {
            LineStringPtr poKmlLineString = std::static_pointer_cast<kmldom::LineString>(poKmlGeometry);

            if (poKmlLineString->has_Extrude())
            {
                pbExtrude = poKmlLineString->get_Extrude();
                return true;
            }

            break;
        }
        case kmldom::Type_LinearRing:
        {
            break;
        }
        case kmldom::Type_Polygon:
        {
            PolygonPtr poKmlPolygon = std::static_pointer_cast<kmldom::Polygon>(poKmlGeometry);

            if (poKmlPolygon->has_Extrude())
            {
                pbExtrude = poKmlPolygon->get_Extrude();
                return true;
            }

            break;
        }
        case kmldom::Type_MultiGeometry:
        {
            MultiGeometryPtr poKmlMultiGeometry =
                std::static_pointer_cast<kmldom::MultiGeometry>(poKmlGeometry);

            const size_t nGeom = poKmlMultiGeometry->get_Geometry_array_size();
            for (size_t i = 0; i < nGeom; i++)
            {
                if (kml2extrude_rec(
                        poKmlMultiGeometry->get_Geometry_array_at(i),
                        pbExtrude))
                    return true;
            }

            break;
        }
        default:
        {
            break;
        }
    }

    return false;
}

/******************************************************************************
 Recursive function to read tessellate from the geometry.
******************************************************************************/

static bool kml2tessellate_rec(elementPtr poKmlGeometry, TessellatePtr pnTessellate)
{
    switch (poKmlGeometry->Type())
    {
        case kmldom::Type_Point:
        {
            break;
        }
        case kmldom::Type_LineString:
        {
            LineStringPtr poKmlLineString = std::static_pointer_cast<kmldom::LineString>(poKmlGeometry);

            if (poKmlLineString->has_Tessellate())
            {
                pnTessellate = poKmlLineString->get_Tessellate();
                return true;
            }

            break;
        }
        case kmldom::Type_LinearRing:
        {
            break;
        }
        case kmldom::Type_Polygon:
        {
            PolygonPtr poKmlPolygon = std::static_pointer_cast<kmldom::Polygon>(poKmlGeometry);

            if (poKmlPolygon->has_Tessellate())
            {
                pnTessellate = poKmlPolygon->get_Tessellate();
                return true;
            }

            break;
        }
        case kmldom::Type_MultiGeometry:
        {
            MultiGeometryPtr poKmlMultiGeometry =
                std::static_pointer_cast<kmldom::MultiGeometry>(poKmlGeometry);

            const size_t nGeom = poKmlMultiGeometry->get_Geometry_array_size();
            for (size_t i = 0; i < nGeom; i++)
            {
                if (kml2tessellate_rec(
                        poKmlMultiGeometry->get_Geometry_array_at(i),
                        pnTessellate))
                    return true;
            }

            break;
        }
        default:
            break;
    }

    return false;
}

/************************************************************************/
/*                       ogrkmlSetAltitudeMode()                        */
/************************************************************************/

static void ogrkmlSetAltitudeMode(OGRFeature *poOgrFeat, int iField,
                                  int nAltitudeMode, bool bIsGX)
{
    if (!bIsGX)
    {
        switch (nAltitudeMode)
        {
            case kmldom::kmlALTITUDEMODE_CLAMPTOGROUND:
                poOgrFeat->SetField(iField, "clampToGround");
                break;

            case kmldom::kmlALTITUDEMODE_RELATIVETOGROUND:
                poOgrFeat->SetField(iField, "relativeToGround");
                break;

            case kmldom::kmlALTITUDEMODE_ABSOLUTE:
                poOgrFeat->SetField(iField, "absolute");
                break;
        }
    }
    else
    {
        switch (nAltitudeMode)
        {
            case kmldom::gxALTITUDEMODE_RELATIVETOSEAFLOOR:
                poOgrFeat->SetField(iField, "relativeToSeaFloor");
                break;

            case kmldom::gxALTITUDEMODE_CLAMPTOSEAFLOOR:
                poOgrFeat->SetField(iField, "clampToSeaFloor");
                break;
        }
    }
}

/************************************************************************/
/*                             TrimSpaces()                             */
/************************************************************************/

static const char *TrimSpaces(CPLString &oText)
{
    // SerializePretty() adds a new line before the data
    // ands trailing spaces. I believe this is wrong
    // as it breaks round-tripping.

    // Trim trailing spaces.
    while (!oText.empty() && oText.back() == ' ')
        oText.pop_back();

    // Skip leading newline and spaces.
    const char *pszText = oText.c_str();
    if (pszText[0] == '\n')
        pszText++;
    while (pszText[0] == ' ')
        pszText++;

    return pszText;
}

/************************************************************************/
/*                          kmldatetime2ogr()                           */
/************************************************************************/

static void kmldatetime2ogr(OGRFeature *poOgrFeat, const char *pszOGRField,
                            const std::string &osKmlDateTime)
{
    const int iField = poOgrFeat->GetFieldIndex(pszOGRField);

    if (iField > -1)
    {
        OGRField sField;

        if (OGRParseXMLDateTime(osKmlDateTime.c_str(), &sField))
            poOgrFeat->SetField(iField, &sField);
    }
}

/******************************************************************************
 function to read kml into ogr fields
******************************************************************************/

void kml2field(OGRFeature *poOgrFeat, featurePtr poKmlFeature,
               const fieldconfig &oFC,
               const std::map<std::string, int> &mapSimpleFieldNameToOgrFieldIx)
{
    /***** id *****/
    
    if (poKmlFeature->has_id())
    {
        const std::string oKmlId = poKmlFeature->get_id();
        int iField = poOgrFeat->GetFieldIndex(oFC.idfield);

        if (iField > -1)
            poOgrFeat->SetField(iField, oKmlId.c_str());
    }
    /***** name *****/

    if (poKmlFeature->has_Name())
    {
        const std::string oKmlName = poKmlFeature->get_Name()->get_value();
        int iField = poOgrFeat->GetFieldIndex(oFC.namefield);

        if (iField > -1)
            poOgrFeat->SetField(iField, oKmlName.c_str());
    }

    /***** description *****/

    if (poKmlFeature->has_Description())
    {
        const std::string oKmlDesc = poKmlFeature->get_Description()->get_value();
        int iField = poOgrFeat->GetFieldIndex(oFC.descfield);

        if (iField > -1)
            poOgrFeat->SetField(iField, oKmlDesc.c_str());
    }

    if (poKmlFeature->has_TimeSpan())
    {
        /***** timestamp *****/

        if (poKmlFeature->has_TimeStamp())
        {
            TimeStampPtr poKmlTimeStamp = poKmlFeature->get_TimeStamp();
         
            if (poKmlTimeStamp->has_When())
            {
                const std::string oKmlWhen = poKmlTimeStamp->get_When()->get_value();
                kmldatetime2ogr(poOgrFeat, oFC.tsfield, oKmlWhen);
            }
        }
        else if (poKmlFeature->has_GxTimeStamp())
        {
            GxTimeStampPtr poKmlTimeStamp = poKmlFeature->get_GxTimeStamp();

            if (poKmlTimeStamp->has_When())
            {
                const std::string oKmlWhen = poKmlTimeStamp->get_When()->get_value();
                kmldatetime2ogr(poOgrFeat, oFC.tsfield, oKmlWhen);
            }
        }

        /***** timespan *****/

        if (poKmlFeature->has_TimeSpan())
        {
            TimeSpanPtr poKmlTimeSpan = poKmlFeature->get_TimeSpan();

            /***** begin *****/

            if (poKmlTimeSpan && poKmlTimeSpan->has_Begin())
            {
                const std::string oKmlWhen = poKmlTimeSpan->get_Begin()->get_value();
                kmldatetime2ogr(poOgrFeat, oFC.beginfield, oKmlWhen);
            }

            /***** end *****/

            if (poKmlTimeSpan && poKmlTimeSpan->has_End())
            {
                const std::string oKmlWhen = poKmlTimeSpan->get_End()->get_value();
                kmldatetime2ogr(poOgrFeat, oFC.endfield, oKmlWhen);
            }
        }

        if (poKmlFeature->has_GxTimeSpan())
        {
            TimeSpanPtr poKmlTimeSpan = poKmlFeature->get_GxTimeSpan();

            /***** begin *****/

            if (poKmlTimeSpan && poKmlTimeSpan->has_Begin())
            {
                const std::string oKmlWhen =
                    poKmlTimeSpan->get_Begin()->get_value();
                kmldatetime2ogr(poOgrFeat, oFC.beginfield, oKmlWhen);
            }

            /***** end *****/

            if (poKmlTimeSpan && poKmlTimeSpan->has_End())
            {
                const std::string oKmlWhen = poKmlTimeSpan->get_End()->get_value();
                kmldatetime2ogr(poOgrFeat, oFC.endfield, oKmlWhen);
            }
        }
    }

    /***** placemark *****/
    PlacemarkPtr poKmlPlacemark = nullptr;

    if (poKmlFeature->Type() == kmldom::Type_Placemark)
    {
        poKmlPlacemark =
            std::static_pointer_cast<kmldom::Placemark>(poKmlFeature);
    }

    if (poKmlPlacemark)
    {
        elementPtr poKmlGeometry = nullptr;

        if (poKmlPlacemark->has_LinearRing())
        {
            poKmlGeometry = poKmlPlacemark->get_LinearRing();
        }
        else if (poKmlPlacemark->has_LineString())
        {
            poKmlGeometry = poKmlPlacemark->get_LineString();
        }
        else if (poKmlPlacemark->has_MultiGeometry())
        {
            poKmlGeometry = poKmlPlacemark->get_MultiGeometry();
        }
        else if (poKmlPlacemark->has_Point())
        {
            poKmlGeometry = poKmlPlacemark->get_Point();
        }
        else if (poKmlPlacemark->has_Polygon())
        {
            poKmlGeometry = poKmlPlacemark->get_Polygon();
        }

        if (poKmlGeometry != nullptr)
        {
            /***** altitudeMode *****/
            int bIsGX = false;
            int nAltitudeMode = -1;

            int iField = poOgrFeat->GetFieldIndex(oFC.altitudeModefield);

            if (iField > -1)
            {
                kmldom::AltitudeModePtr altMode = kmldom::AltitudeMode::Make();
                altMode->Consume(altMode->CreateEnumField(iField));

                if (kml2altitudemode_rec(poKmlGeometry, altMode, &bIsGX))
                {
                    ogrkmlSetAltitudeMode(poOgrFeat, iField, nAltitudeMode,
                                          CPL_TO_BOOL(bIsGX));
                }
            }

            /***** tessellate *****/
            int nTessellate = -1;

            kmldom::TessellatePtr poKmlTessellate = kmldom::Tessellate::Make();

            kml2tessellate_rec(poKmlGeometry, poKmlTessellate);

            iField = poOgrFeat->GetFieldIndex(oFC.tessellatefield);
            if (iField > -1)
                poOgrFeat->SetField(iField, nTessellate);

            /***** extrude *****/

            bool bExtrude = false;

            kmldom::ExtrudePtr poKmlExtrude = kmldom::Extrude::Make();

            kml2extrude_rec(poKmlGeometry, poKmlExtrude);

            iField = poOgrFeat->GetFieldIndex(oFC.extrudefield);
            if (iField > -1)
                poOgrFeat->SetField(iField, bExtrude ? 1 : 0);

            /***** special case for gx:Track ******/
            /* we set the first timestamp as begin and the last one as end */
            if (poKmlGeometry->Type() == kmldom::Type_GxTrack &&
                !poKmlFeature->has_TimeSpan() && !poKmlFeature->has_TimeStamp())
            {
                GxTrackPtr poKmlGxTrack = std::static_pointer_cast<kmldom::GxTrack>(poKmlGeometry);
                if (poKmlGxTrack)
                {
                    const size_t nCoords = poKmlGxTrack->get_When_array_size();
                    if (nCoords > 0)
                    {
                        kmldatetime2ogr(poOgrFeat, oFC.beginfield,
                                        poKmlGxTrack->get_When_array_at(0)->get_value());
                        kmldatetime2ogr(
                            poOgrFeat, oFC.endfield,
                            poKmlGxTrack->get_When_array_at(nCoords - 1)->get_value());
                    }
                }
            }

            /***** special case for gx:MultiTrack ******/
            /* we set the first timestamp as begin and the last one as end */
            else if (poKmlGeometry->Type() == kmldom::Type_GxMultiTrack &&
                     !poKmlFeature->has_TimeSpan() && !poKmlFeature->has_TimeStamp())
            {
                GxMultiTrackPtr poKmlGxMultiTrack =
                    std::static_pointer_cast<kmldom::GxMultiTrack>(poKmlGeometry);
                if (poKmlGxMultiTrack)
                {
                    const size_t nGeom =
                        poKmlGxMultiTrack->get_GxTrack_array_size();
                    if (nGeom >= 1)
                    {
                        {
                            GxTrackPtr poKmlGxTrack =
                                poKmlGxMultiTrack->get_GxTrack_array_at(0);
                            const size_t nCoords =
                                poKmlGxTrack->get_When_array_size();
                            if (nCoords > 0)
                            {
                                kmldatetime2ogr(
                                    poOgrFeat, oFC.beginfield,
                                    poKmlGxTrack->get_When_array_at(0)->get_value());
                            }
                        }

                        {
                            GxTrackPtr poKmlGxTrack =
                                poKmlGxMultiTrack->get_GxTrack_array_at(nGeom -
                                                                         1);
                            const size_t nCoords =
                                poKmlGxTrack->get_When_array_size();
                            if (nCoords > 0)
                            {
                                kmldatetime2ogr(
                                    poOgrFeat, oFC.endfield,
                                    poKmlGxTrack->get_When_array_at(nCoords - 1)
                                        ->get_value());
                            }
                        }
                    }
                }
            }
        }
    }

    /***** camera *****/

    else if (poKmlPlacemark && poKmlPlacemark->has_Camera())
    {
        const CameraPtr camera = poKmlPlacemark->get_Camera();

        if (camera->has_Heading())
        {
            int iField = poOgrFeat->GetFieldIndex(oFC.headingfield);
            if (iField > -1)
                poOgrFeat->SetField(iField, camera->get_Heading()->get_value());
        }

        if (camera->has_Tilt())
        {
            int iField = poOgrFeat->GetFieldIndex(oFC.tiltfield);
            if (iField > -1)
                poOgrFeat->SetField(iField, camera->get_Tilt()->get_value());
        }

        if (camera->has_Roll())
        {
            int iField = poOgrFeat->GetFieldIndex(oFC.rollfield);
            if (iField > -1)
                poOgrFeat->SetField(iField, camera->get_Roll()->get_value());
        }

        int iField = poOgrFeat->GetFieldIndex(oFC.altitudeModefield);

        if (iField > -1)
        {
            if (camera->has_AltitudeMode())
            {
                const int nAltitudeMode =
                    camera->get_AltitudeMode()->get_enumValue();
                ogrkmlSetAltitudeMode(poOgrFeat, iField, nAltitudeMode, false);
            }
            else if (camera->has_GxAltitudeMode())
            {
                const int nAltitudeMode = camera->get_GxAltitudeMode()->get_enumValue();
                ogrkmlSetAltitudeMode(poOgrFeat, iField, nAltitudeMode, true);
            }
        }
    }
    /***** ground overlay *****/
    else if (poKmlFeature->Type() == kmldom::Type_GroundOverlay)
    {
        GroundOverlayPtr poKmlGroundOverlay =
            std::static_pointer_cast<kmldom::GroundOverlay>(poKmlFeature);

        /***** icon *****/
        int iField = poOgrFeat->GetFieldIndex(oFC.iconfield);
        if (iField > -1)
        {
            if (poKmlGroundOverlay->has_Icon())
            {
                IconPtr icon = poKmlGroundOverlay->get_Icon();
                if (icon->has_Href())
                {
                    poOgrFeat->SetField(iField, icon->get_Href()->get_value());
                }
            }
        }

        /***** drawOrder *****/
        iField = poOgrFeat->GetFieldIndex(oFC.drawOrderfield);
        if (iField > -1)
        {
            if (poKmlGroundOverlay->has_DrawOrder())
            {
                poOgrFeat->SetField(iField,
                                    poKmlGroundOverlay->get_DrawOrder()->get_value());
            }
        }

        /***** altitudeMode *****/

        iField = poOgrFeat->GetFieldIndex(oFC.altitudeModefield);

        if (iField > -1)
        {
            if (poKmlGroundOverlay->has_AltitudeMode())
            {
                switch (poKmlGroundOverlay->get_AltitudeMode()->get_enumValue())
                {
                    case kmldom::kmlALTITUDEMODE_CLAMPTOGROUND:
                        poOgrFeat->SetField(iField, "clampToGround");
                        break;

                    case kmldom::kmlALTITUDEMODE_RELATIVETOGROUND:
                        poOgrFeat->SetField(iField, "relativeToGround");
                        break;

                    case kmldom::kmlALTITUDEMODE_ABSOLUTE:
                        poOgrFeat->SetField(iField, "absolute");
                        break;
                }
            }
            else if (poKmlGroundOverlay->has_GxAltitudeMode())
            {
                switch (poKmlGroundOverlay->get_GxAltitudeMode()->get_enumValue())
                {
                    case kmldom::gxALTITUDEMODE_RELATIVETOSEAFLOOR:
                        poOgrFeat->SetField(iField, "relativeToSeaFloor");
                        break;

                    case kmldom::gxALTITUDEMODE_CLAMPTOSEAFLOOR:
                        poOgrFeat->SetField(iField, "clampToSeaFloor");
                        break;
                }
            }
        }
    }

    /***** visibility *****/
    const int nVisibility = poKmlFeature->has_Visibility()
                                ? std::stoi(poKmlFeature->get_Visibility()->get_value())
                                : -1;

    int iField = poOgrFeat->GetFieldIndex(oFC.visibilityfield);

    if (iField > -1)
        poOgrFeat->SetField(iField, nVisibility);

    /***** snippet *****/

    if (poKmlFeature->has_Snippet())
    {
        CPLString oText = poKmlFeature->get_Snippet()->get_value();

        iField = poOgrFeat->GetFieldIndex(oFC.snippetfield);

        if (iField > -1)
            poOgrFeat->SetField(iField, TrimSpaces(oText));
    }

    /***** extended schema *****/
    
    if (poKmlFeature->has_ExtendedData())
    {
        ExtendedDataPtr poKmlExtendedData = poKmlFeature->get_ExtendedData();

        /***** loop over the schemadata_arrays *****/

        const size_t nSchemaData =
            poKmlExtendedData->get_SchemaData_array_size();

        for (size_t iSchemaData = 0; iSchemaData < nSchemaData; iSchemaData++)
        {
            SchemaDataPtr poKmlSchemaData =
                poKmlExtendedData->get_SchemaData_array_at(iSchemaData);

            /***** loop over the simpledata array *****/

            const size_t nSimpleData =
                poKmlSchemaData->get_SimpleData_array_size();

            for (size_t iSimpleData = 0; iSimpleData < nSimpleData;
                 iSimpleData++)
            {
                SimpleDataPtr poKmlSimpleData =
                    poKmlSchemaData->get_SimpleData_array_at(iSimpleData);

                /***** find the field index *****/

                iField = -1;

                if (poKmlSimpleData->has_name())
                {
                    const std::string oName = poKmlSimpleData->get_name();
                    const auto oIter =
                        mapSimpleFieldNameToOgrFieldIx.find(oName);
                    if (oIter != mapSimpleFieldNameToOgrFieldIx.end())
                        iField = oIter->second;
                }

                /***** if it has trxt set the field *****/

                if (iField > -1 && poKmlSimpleData->has_value())
                {
                    CPLString oText = poKmlSimpleData->get_value();

                    poOgrFeat->SetField(iField, TrimSpaces(oText));
                }
            }
        }

        if (nSchemaData == 0 && poKmlExtendedData->get_Data_array_size() > 0)
        {
            const bool bLaunderFieldNames = CPLTestBool(
                CPLGetConfigOption("LIBKML_LAUNDER_FIELD_NAMES", "YES"));
            const size_t nDataArraySize =
                poKmlExtendedData->get_Data_array_size();
            for (size_t i = 0; i < nDataArraySize; i++)
            {
                const DataPtr &data = poKmlExtendedData->get_Data_array_at(i);
                if (data->has_name() && data->has_value())
                {
                    CPLString osName = std::string(data->get_name());
                    if (bLaunderFieldNames)
                        osName = OGRLIBKMLLayer::LaunderFieldNames(osName);
                    iField = poOgrFeat->GetFieldIndex(osName);
                    if (iField >= 0)
                    {
                        poOgrFeat->SetField(iField, data->get_value().c_str());
                    }
                }
            }
        }
    }
}

/******************************************************************************
 function create a simplefield from a FieldDefn
******************************************************************************/

SimpleFieldPtr FieldDef2kml(const OGRFieldDefn *poOgrFieldDef,
                            bool bApproxOK,
                            const fieldconfig &oFC)
{
    const char *pszFieldName = poOgrFieldDef->GetNameRef();

    if (EQUAL(pszFieldName, oFC.idfield) ||
        EQUAL(pszFieldName, oFC.namefield) ||
        EQUAL(pszFieldName, oFC.descfield) ||
        EQUAL(pszFieldName, oFC.tsfield) ||
        EQUAL(pszFieldName, oFC.beginfield) ||
        EQUAL(pszFieldName, oFC.endfield) ||
        EQUAL(pszFieldName, oFC.altitudeModefield) ||
        EQUAL(pszFieldName, oFC.tessellatefield) ||
        EQUAL(pszFieldName, oFC.extrudefield) ||
        EQUAL(pszFieldName, oFC.visibilityfield) ||
        EQUAL(pszFieldName, oFC.drawOrderfield) ||
        EQUAL(pszFieldName, oFC.iconfield) ||
        EQUAL(pszFieldName, oFC.headingfield) ||
        EQUAL(pszFieldName, oFC.tiltfield) ||
        EQUAL(pszFieldName, oFC.rollfield) ||
        EQUAL(pszFieldName, oFC.snippetfield) ||
        EQUAL(pszFieldName, oFC.modelfield) ||
        EQUAL(pszFieldName, oFC.scalexfield) ||
        EQUAL(pszFieldName, oFC.scaleyfield) ||
        EQUAL(pszFieldName, oFC.scalezfield) ||
        EQUAL(pszFieldName, oFC.networklinkfield) ||
        EQUAL(pszFieldName, oFC.networklink_refreshvisibility_field) ||
        EQUAL(pszFieldName, oFC.networklink_flytoview_field) ||
        EQUAL(pszFieldName, oFC.networklink_refreshMode_field) ||
        EQUAL(pszFieldName, oFC.networklink_refreshInterval_field) ||
        EQUAL(pszFieldName, oFC.networklink_viewRefreshMode_field) ||
        EQUAL(pszFieldName, oFC.networklink_viewRefreshTime_field) ||
        EQUAL(pszFieldName, oFC.networklink_viewBoundScale_field) ||
        EQUAL(pszFieldName, oFC.networklink_viewFormat_field) ||
        EQUAL(pszFieldName, oFC.networklink_httpQuery_field) ||
        EQUAL(pszFieldName, oFC.camera_longitude_field) ||
        EQUAL(pszFieldName, oFC.camera_latitude_field) ||
        EQUAL(pszFieldName, oFC.camera_altitude_field) ||
        EQUAL(pszFieldName, oFC.camera_altitudemode_field) ||
        EQUAL(pszFieldName, oFC.photooverlayfield) ||
        EQUAL(pszFieldName, oFC.leftfovfield) ||
        EQUAL(pszFieldName, oFC.rightfovfield) ||
        EQUAL(pszFieldName, oFC.bottomfovfield) ||
        EQUAL(pszFieldName, oFC.topfovfield) ||
        EQUAL(pszFieldName, oFC.nearfield) ||
        EQUAL(pszFieldName, oFC.photooverlay_shape_field) ||
        EQUAL(pszFieldName, oFC.imagepyramid_tilesize_field) ||
        EQUAL(pszFieldName, oFC.imagepyramid_maxwidth_field) ||
        EQUAL(pszFieldName, oFC.imagepyramid_maxheight_field) ||
        EQUAL(pszFieldName, oFC.imagepyramid_gridorigin_field))
    {
        return nullptr;
    }

    SimpleFieldPtr poKmlSimpleField = kmldom::SimpleField::Make();
    poKmlSimpleField->Consume(kmldom::Field::Create(kmldom::Type_name, pszFieldName));

    switch (poOgrFieldDef->GetType())
    {
        case OFTInteger:
        case OFTIntegerList:
            poKmlSimpleField->Consume(kmldom::Field::Create(kmldom::Type_atomGxType,
                poOgrFieldDef->GetSubType() == OFSTBoolean ? "bool" : "int"));
            return poKmlSimpleField;

        case OFTReal:
        case OFTRealList:
            poKmlSimpleField->Consume(kmldom::Field::Create(kmldom::Type_atomGxType,
                poOgrFieldDef->GetSubType() == OFSTFloat32 ? "float"
                                                           : "double"));
            return poKmlSimpleField;

        case OFTString:
        case OFTStringList:
            poKmlSimpleField->Consume(kmldom::Field::Create(kmldom::Type_atomGxType, "string"));
            return poKmlSimpleField;

        case OFTInteger64:
            if (bApproxOK)
            {
                poKmlSimpleField->Consume(kmldom::Field::Create(kmldom::Type_atomGxType, "string"));
                return poKmlSimpleField;
            }
            break;

            /***** kml has these types but as timestamp/timespan *****/
        case OFTDate:
        case OFTTime:
        case OFTDateTime:
            if (bApproxOK)
            {
                poKmlSimpleField->Consume(kmldom::Field::Create(kmldom::Type_atomGxType, "string"));
                return poKmlSimpleField;
            }
            break;

        default:
            poKmlSimpleField->Consume(kmldom::Field::Create(kmldom::Type_atomGxType, "string"));
            return poKmlSimpleField;
    }

    return nullptr;
}

/******************************************************************************
 function to add the simpleFields in a schema to a featuredefn
******************************************************************************/

void kml2FeatureDef(SchemaPtr poKmlSchema, OGRFeatureDefn *poOgrFeatureDefn,
                    std::map<std::string, int> &mapSimpleFieldNameToOgrFieldIx,
                    std::set<std::string> &oSetSimpleFields)
{
    const size_t nSimpleFields = poKmlSchema->get_SimpleField_array_size();

    for (size_t iSimpleField = 0; iSimpleField < nSimpleFields; iSimpleField++)
    {
        SimpleFieldPtr poKmlSimpleField =
            poKmlSchema->get_SimpleField_array_at(iSimpleField);

        const char *pszType = "string";
        std::string osType;

        if (poKmlSimpleField->has_atomGxType())
        {
            osType = poKmlSimpleField->get_atomGxType();

            pszType = osType.c_str();
        }

        std::string osName;
        if (poKmlSimpleField->has_name())
        {
            osName = poKmlSimpleField->get_name();
        }
        else
            continue;

        int counter = 2;
        const std::string osNameRadix = osName;
        const CPLString osNameLower = CPLString(osName).tolower();
        if (cpl::contains(oSetSimpleFields, osNameLower))
            continue;
        oSetSimpleFields.insert(osNameLower);

        mapSimpleFieldNameToOgrFieldIx[osNameRadix] =
            poOgrFeatureDefn->GetFieldCount();

        while (poOgrFeatureDefn->GetFieldIndex(osName.c_str()) >= 0)
        {
            osName = osNameRadix + std::to_string(counter);
            ++counter;
        }

        if (EQUAL(pszType, "bool") || EQUAL(pszType, "boolean"))
        {
            OGRFieldDefn ogrFieldDefn(osName.c_str(), OFTInteger);
            ogrFieldDefn.SetSubType(OFSTBoolean);
            poOgrFeatureDefn->AddFieldDefn(&ogrFieldDefn);
        }
        else if (EQUAL(pszType, "int") || EQUAL(pszType, "short") ||
                 EQUAL(pszType, "ushort"))
        {
            OGRFieldDefn ogrFieldDefn(osName.c_str(), OFTInteger);
            poOgrFeatureDefn->AddFieldDefn(&ogrFieldDefn);
        }
        else if (EQUAL(pszType, "uint"))
        {
            OGRFieldDefn ogrFieldDefn(osName.c_str(), OFTInteger64);
            poOgrFeatureDefn->AddFieldDefn(&ogrFieldDefn);
        }
        else if (EQUAL(pszType, "float") || EQUAL(pszType, "double"))
        {
            // We write correctly 'double' for 64-bit since GDAL 3.11.1.
            // In prior versions we wrote 'float', so it is premature
            // on reading to set OFSTFloat32 when reading 'float'
            OGRFieldDefn ogrFieldDefn(osName.c_str(), OFTReal);
            poOgrFeatureDefn->AddFieldDefn(&ogrFieldDefn);
        }
        else  // string, or any other unrecognized type.
        {
            OGRFieldDefn ogrFieldDefn(osName.c_str(), OFTString);
            poOgrFeatureDefn->AddFieldDefn(&ogrFieldDefn);
        }
    }
}

/*******************************************************************************
 * function to fetch the field config options
 *
 *******************************************************************************/

void get_fieldconfig(struct fieldconfig *oFC)
{
    oFC->idfield = CPLGetConfigOption("LIBKML_ID_FIELD", "id");
    oFC->namefield = CPLGetConfigOption("LIBKML_NAME_FIELD", "Name");
    oFC->descfield =
        CPLGetConfigOption("LIBKML_DESCRIPTION_FIELD", "description");
    oFC->tsfield = CPLGetConfigOption("LIBKML_TIMESTAMP_FIELD", "timestamp");
    oFC->beginfield = CPLGetConfigOption("LIBKML_BEGIN_FIELD", "begin");
    oFC->endfield = CPLGetConfigOption("LIBKML_END_FIELD", "end");
    oFC->altitudeModefield =
        CPLGetConfigOption("LIBKML_ALTITUDEMODE_FIELD", "altitudeMode");
    oFC->tessellatefield =
        CPLGetConfigOption("LIBKML_TESSELLATE_FIELD", "tessellate");
    oFC->extrudefield = CPLGetConfigOption("LIBKML_EXTRUDE_FIELD", "extrude");
    oFC->visibilityfield =
        CPLGetConfigOption("LIBKML_VISIBILITY_FIELD", "visibility");
    oFC->drawOrderfield =
        CPLGetConfigOption("LIBKML_DRAWORDER_FIELD", "drawOrder");
    oFC->iconfield = CPLGetConfigOption("LIBKML_ICON_FIELD", "icon");
    oFC->headingfield = CPLGetConfigOption("LIBKML_HEADING_FIELD", "heading");
    oFC->tiltfield = CPLGetConfigOption("LIBKML_TILT_FIELD", "tilt");
    oFC->rollfield = CPLGetConfigOption("LIBKML_ROLL_FIELD", "roll");
    oFC->snippetfield = CPLGetConfigOption("LIBKML_SNIPPET_FIELD", "snippet");
    oFC->modelfield = CPLGetConfigOption("LIBKML_MODEL_FIELD", "model");
    oFC->scalexfield = CPLGetConfigOption("LIBKML_SCALE_X_FIELD", "scale_x");
    oFC->scaleyfield = CPLGetConfigOption("LIBKML_SCALE_Y_FIELD", "scale_y");
    oFC->scalezfield = CPLGetConfigOption("LIBKML_SCALE_Z_FIELD", "scale_z");
    oFC->networklinkfield =
        CPLGetConfigOption("LIBKML_NETWORKLINK_FIELD", "networklink");
    oFC->networklink_refreshvisibility_field =
        CPLGetConfigOption("LIBKML_NETWORKLINK_REFRESHVISIBILITY_FIELD",
                           "networklink_refreshvisibility");
    oFC->networklink_flytoview_field = CPLGetConfigOption(
        "LIBKML_NETWORKLINK_FLYTOVIEW_FIELD", "networklink_flytoview");
    oFC->networklink_refreshMode_field = CPLGetConfigOption(
        "LIBKML_NETWORKLINK_REFRESHMODE_FIELD", "networklink_refreshmode");
    oFC->networklink_refreshInterval_field =
        CPLGetConfigOption("LIBKML_NETWORKLINK_REFRESHINTERVAL_FIELD",
                           "networklink_refreshinterval");
    oFC->networklink_viewRefreshMode_field =
        CPLGetConfigOption("LIBKML_NETWORKLINK_VIEWREFRESHMODE_FIELD",
                           "networklink_viewrefreshmode");
    oFC->networklink_viewRefreshTime_field =
        CPLGetConfigOption("LIBKML_NETWORKLINK_VIEWREFRESHTIME_FIELD",
                           "networklink_viewrefreshtime");
    oFC->networklink_viewBoundScale_field =
        CPLGetConfigOption("LIBKML_NETWORKLINK_VIEWBOUNDSCALE_FIELD",
                           "networklink_viewboundscale");
    oFC->networklink_viewFormat_field = CPLGetConfigOption(
        "LIBKML_NETWORKLINK_VIEWFORMAT_FIELD", "networklink_viewformat");
    oFC->networklink_httpQuery_field = CPLGetConfigOption(
        "LIBKML_NETWORKLINK_HTTPQUERY_FIELD", "networklink_httpquery");
    oFC->camera_longitude_field =
        CPLGetConfigOption("LIBKML_CAMERA_LONGITUDE_FIELD", "camera_longitude");
    oFC->camera_latitude_field =
        CPLGetConfigOption("LIBKML_CAMERA_LATITUDE_FIELD", "camera_latitude");
    oFC->camera_altitude_field =
        CPLGetConfigOption("LIBKML_CAMERA_ALTITUDE_FIELD", "camera_altitude");
    oFC->camera_altitudemode_field = CPLGetConfigOption(
        "LIBKML_CAMERA_ALTITUDEMODE_FIELD", "camera_altitudemode");
    oFC->photooverlayfield =
        CPLGetConfigOption("LIBKML_PHOTOOVERLAY_FIELD", "photooverlay");
    oFC->leftfovfield = CPLGetConfigOption("LIBKML_LEFTFOV_FIELD", "leftfov");
    oFC->rightfovfield =
        CPLGetConfigOption("LIBKML_RIGHTFOV_FIELD", "rightfov");
    oFC->bottomfovfield =
        CPLGetConfigOption("LIBKML_BOTTOMFOV_FIELD", "bottomfov");
    oFC->topfovfield = CPLGetConfigOption("LIBKML_TOPFOV_FIELD", "topfov");
    oFC->nearfield = CPLGetConfigOption("LIBKML_NEARFOV_FIELD", "near");
    oFC->photooverlay_shape_field = CPLGetConfigOption(
        "LIBKML_PHOTOOVERLAY_SHAPE_FIELD", "photooverlay_shape");
    oFC->imagepyramid_tilesize_field = CPLGetConfigOption(
        "LIBKML_IMAGEPYRAMID_TILESIZE", "imagepyramid_tilesize");
    oFC->imagepyramid_maxwidth_field = CPLGetConfigOption(
        "LIBKML_IMAGEPYRAMID_MAXWIDTH", "imagepyramid_maxwidth");
    oFC->imagepyramid_maxheight_field = CPLGetConfigOption(
        "LIBKML_IMAGEPYRAMID_MAXHEIGHT", "imagepyramid_maxheight");
    oFC->imagepyramid_gridorigin_field = CPLGetConfigOption(
        "LIBKML_IMAGEPYRAMID_GRIDORIGIN", "imagepyramid_gridorigin");
}

/************************************************************************/
/*                     kmlAltitudeModeFromString()                      */
/************************************************************************/

int kmlAltitudeModeFromString(const char *pszAltitudeMode, int &isGX)
{
    isGX = FALSE;
    int iAltitudeMode = static_cast<int>(kmldom::kmlALTITUDEMODE_CLAMPTOGROUND);

    if (EQUAL(pszAltitudeMode, "clampToGround"))
    {
        iAltitudeMode = static_cast<int>(kmldom::kmlALTITUDEMODE_CLAMPTOGROUND);
    }
    else if (EQUAL(pszAltitudeMode, "relativeToGround"))
    {
        iAltitudeMode = static_cast<int>(kmldom::kmlALTITUDEMODE_RELATIVETOGROUND);
    }
    else if (EQUAL(pszAltitudeMode, "absolute"))
    {
        iAltitudeMode = static_cast<int>(kmldom::kmlALTITUDEMODE_ABSOLUTE);
    }
    else if (EQUAL(pszAltitudeMode, "relativeToSeaFloor"))
    {
        iAltitudeMode =
            static_cast<int>(kmldom::gxALTITUDEMODE_RELATIVETOSEAFLOOR);
        isGX = TRUE;
    }
    else if (EQUAL(pszAltitudeMode, "clampToSeaFloor"))
    {
        iAltitudeMode =
            static_cast<int>(kmldom::gxALTITUDEMODE_CLAMPTOSEAFLOOR);
        isGX = TRUE;
    }
    else
    {
        CPLError(CE_Warning, CPLE_NotSupported,
                 "Unrecognized value for altitudeMode: %s", pszAltitudeMode);
    }

    return iAltitudeMode;
}
