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

#include <string>

#include "ogr_libkml.h"
#include "cpl_error.h"
#include "ogrlibkmlfeature.h"
#include "ogrlibkmlfield.h"
#include "ogrlibkmlstyle.h"

#include <algorithm>
#include <set>

using kmldom::CameraPtr;
using kmldom::ChangePtr;
using kmldom::CreatePtr;
using kmldom::DataPtr;
using kmldom::DeletePtr;
using kmldom::DocumentPtr;
using kmldom::elementPtr;
using kmldom::ExtendedDataPtr;
using kmldom::featurePtr;
using kmldom::FolderPtr;
using kmldom::GroundOverlayPtr;
using kmldom::IconPtr;
using kmldom::KmlPtr;
using kmldom::LatLonAltBoxPtr;
using kmldom::LodPtr;
using kmldom::LookAtPtr;
using kmldom::PlacemarkPtr;
using kmldom::RegionPtr;
using kmldom::SchemaDataPtr;
using kmldom::ScreenOverlayPtr;
using kmldom::SimpleFieldPtr;
using kmldom::UpdatePtr;
using kmlconvenience::BboxPtr;

/************************************************************************/
/*                    OGRLIBKMLGetSanitizedNCName()                     */
/************************************************************************/

CPLString OGRLIBKMLGetSanitizedNCName(const char *pszName)
{
    CPLString osName;
    // (Approximate) validation rules for a valid NCName.

    // If the first character is illegal as a first character, but allowed in
    // later positions, prepend an initial underscore
    // (cf https://github.com/OSGeo/gdal/issues/9538)
    if (pszName[0] == '-' || pszName[0] == '.' ||
        (pszName[0] >= '0' && pszName[0] <= '9'))
    {
        osName = "_";
    }
    osName += pszName;

    for (size_t i = 0; i < osName.size(); i++)
    {
        char ch = osName[i];
        if ((ch >= 'A' && ch <= 'Z') || ch == '_' || (ch >= 'a' && ch <= 'z') ||
            (ch == '-' || ch == '.' || (ch >= '0' && ch <= '9')))
        {
            /* ok */
        }
        // Always false: ch > 127.
        else
        {
            osName[i] = '_';
        }
    }
    return osName;
}

/******************************************************************************
 OGRLIBKMLLayer constructor

 Args:          pszLayerName    the name of the layer
                eGType          the layers geometry type
                poOgrDS         pointer to the datasource the layer is in
                poKmlRoot       pointer to the root kml element of the layer
                poKmlContainer  pointer to the kml container of the layer
                pszFileName     the filename of the layer
                bNew            true if its a new layer
                bUpdate         true if the layer is writable

 Returns:       nothing

******************************************************************************/

OGRLIBKMLLayer::OGRLIBKMLLayer(
    const char *pszLayerName, OGRwkbGeometryType eGType,
    const OGRSpatialReference *poSRSIn, OGRLIBKMLDataSource *poOgrDS,
    elementPtr poKmlRoot, elementPtr poKmlContainer, UpdatePtr poKmlUpdate,
    const char *pszFileName, bool bNew, bool bUpdateIn)
    : m_bNew(bNew), bUpdate(bUpdateIn), m_pszName(CPLStrdup(pszLayerName)),
      m_pszFileName(CPLStrdup(pszFileName)),
      m_poKmlLayer(poKmlContainer),  // Store the layers container.
      m_poKmlLayerRoot(poKmlRoot),  // Store the root element pointer.
      m_poKmlUpdate(poKmlUpdate), m_poOgrDS(poOgrDS),
      m_poOgrFeatureDefn(new OGRFeatureDefn(pszLayerName)),
      m_poKmlSchema(nullptr), m_poOgrSRS(new OGRSpatialReference(nullptr)),
      m_bReadGroundOverlay(
          CPLTestBool(CPLGetConfigOption("LIBKML_READ_GROUND_OVERLAY", "YES"))),
      m_bUseSimpleField(
          CPLTestBool(CPLGetConfigOption("LIBKML_USE_SIMPLEFIELD", "YES"))),
      m_bWriteRegion(false), m_bRegionBoundsAuto(false),
      m_dfRegionMinLodPixels(0), m_dfRegionMaxLodPixels(-1),
      m_dfRegionMinFadeExtent(0), m_dfRegionMaxFadeExtent(0),
      m_dfRegionMinX(200), m_dfRegionMinY(200), m_dfRegionMaxX(-200),
      m_dfRegionMaxY(-200), m_bUpdateIsFolder(false)
{
    get_fieldconfig(&m_oFieldConfig);

    m_poStyleTable = nullptr;

    m_poOgrSRS->SetWellKnownGeogCS("WGS84");
    m_poOgrSRS->SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);

    // KML should be created as WGS84.
    if (poSRSIn != nullptr)
    {
        if (!m_poOgrSRS->IsSame(poSRSIn))
        {
            m_poCT.reset(
                OGRCreateCoordinateTransformation(poSRSIn, m_poOgrSRS));
            if (m_poCT == nullptr && poOgrDS->IsFirstCTError())
            {
                // If we can't create a transformation, issue a warning - but
                // continue the transformation.
                char *pszWKT = nullptr;

                poSRSIn->exportToPrettyWkt(&pszWKT, FALSE);

                CPLError(
                    CE_Warning, CPLE_AppDefined,
                    "Failed to create coordinate transformation between the "
                    "input coordinate system and WGS84.  This may be because "
                    "they are not transformable.  "
                    "KML geometries may not render correctly.  "
                    "This message will not be issued any more."
                    "\nSource:\n%s\n",
                    pszWKT);

                CPLFree(pszWKT);
                poOgrDS->IssuedFirstCTError();
            }
        }
    }

    m_osSanitizedNCName =
        OGRLIBKMLGetSanitizedNCName(m_poOgrFeatureDefn->GetName());

    SetDescription(m_poOgrFeatureDefn->GetName());
    m_poOgrFeatureDefn->Reference();
    m_poOgrFeatureDefn->SetGeomType(eGType);
    if (m_poOgrFeatureDefn->GetGeomFieldCount() != 0)
        m_poOgrFeatureDefn->GetGeomFieldDefn(0)->SetSpatialRef(m_poOgrSRS);

    /***** was the layer created from a DS::Open *****/
    if (!bNew)
    {
        /***** get the number of features on the layer *****/
        if (m_poKmlLayer->Type() == kmldom::Type_Document)
            nFeatures = static_cast<int>(
                std::static_pointer_cast<kmldom::Document>(m_poKmlLayer)
                    ->get_Feature_array_size());
        else if (m_poKmlLayer->Type() == kmldom::Type_Folder)
            nFeatures = static_cast<int>(
                std::static_pointer_cast<kmldom::Folder>(m_poKmlLayer)
                    ->get_Feature_array_size());

        /***** id field *****/
        OGRFieldDefn oOgrFieldId(m_oFieldConfig.idfield, OFTString);
        m_poOgrFeatureDefn->AddFieldDefn(&oOgrFieldId);

        /***** name field *****/
        OGRFieldDefn oOgrFieldName(m_oFieldConfig.namefield, OFTString);
        m_poOgrFeatureDefn->AddFieldDefn(&oOgrFieldName);

        /***** description field *****/
        OGRFieldDefn oOgrFieldDesc(m_oFieldConfig.descfield, OFTString);
        m_poOgrFeatureDefn->AddFieldDefn(&oOgrFieldDesc);

        /***** timestamp field *****/
        OGRFieldDefn oOgrFieldTs(m_oFieldConfig.tsfield, OFTDateTime);
        m_poOgrFeatureDefn->AddFieldDefn(&oOgrFieldTs);

        /*****  timespan begin field *****/
        OGRFieldDefn oOgrFieldBegin(m_oFieldConfig.beginfield, OFTDateTime);
        m_poOgrFeatureDefn->AddFieldDefn(&oOgrFieldBegin);

        /*****  timespan end field *****/
        OGRFieldDefn oOgrFieldEnd(m_oFieldConfig.endfield, OFTDateTime);
        m_poOgrFeatureDefn->AddFieldDefn(&oOgrFieldEnd);

        /*****  altitudeMode field *****/
        OGRFieldDefn oOgrFieldAltitudeMode(m_oFieldConfig.altitudeModefield,
                                           OFTString);
        m_poOgrFeatureDefn->AddFieldDefn(&oOgrFieldAltitudeMode);

        /***** tessellate field *****/
        OGRFieldDefn oOgrFieldTessellate(m_oFieldConfig.tessellatefield,
                                         OFTInteger);
        m_poOgrFeatureDefn->AddFieldDefn(&oOgrFieldTessellate);

        /***** extrude field *****/
        OGRFieldDefn oOgrFieldExtrude(m_oFieldConfig.extrudefield, OFTInteger);
        m_poOgrFeatureDefn->AddFieldDefn(&oOgrFieldExtrude);

        /***** visibility field *****/
        OGRFieldDefn oOgrFieldVisibility(m_oFieldConfig.visibilityfield,
                                         OFTInteger);
        m_poOgrFeatureDefn->AddFieldDefn(&oOgrFieldVisibility);

        /***** draw order field *****/
        OGRFieldDefn oOgrFieldDrawOrder(m_oFieldConfig.drawOrderfield,
                                        OFTInteger);
        m_poOgrFeatureDefn->AddFieldDefn(&oOgrFieldDrawOrder);

        /***** icon field *****/
        OGRFieldDefn oOgrFieldIcon(m_oFieldConfig.iconfield, OFTString);
        m_poOgrFeatureDefn->AddFieldDefn(&oOgrFieldIcon);

        /***** get the styles *****/
        if (m_poKmlLayer->Type() == kmldom::Type_Document)
            ParseStyles(std::static_pointer_cast<kmldom::Document>(m_poKmlLayer), &m_poStyleTable);

        bool bCanSetKmlSchema = true;

        std::set<std::string> oSetSimpleFields;

        /***** get the schema if the layer is a Document *****/
        if (m_poKmlLayer->Type() == kmldom::Type_Document)
        {
            DocumentPtr poKmlDocument = std::static_pointer_cast<kmldom::Document>(m_poKmlLayer);

            if (poKmlDocument->get_Schema_array_size())
            {
                for (size_t i = 0; i < poKmlDocument->get_Schema_array_size();
                     i++)
                {
                    auto schema = poKmlDocument->get_Schema_array_at(i);
                    if (bCanSetKmlSchema && !m_poKmlSchema)
                    {
                        m_poKmlSchema = schema;
                        bCanSetKmlSchema = false;
                    }
                    else
                    {
                        m_poKmlSchema = nullptr;
                    }
                    kml2FeatureDef(std::move(schema), m_poOgrFeatureDefn,
                                   m_oMapSimpleFieldNameToOgrFieldIx,
                                   oSetSimpleFields);
                }
            }
        }

        /***** the schema is somewhere else *****/
        if (bCanSetKmlSchema)
        {
            /***** try to find the correct schema *****/
            bool bHasHeading = false;
            bool bHasTilt = false;
            bool bHasRoll = false;
            bool bHasSnippet = false;
            elementPtr poKmlFeature = nullptr;
            const bool bLaunderFieldNames = CPLTestBool(
                CPLGetConfigOption("LIBKML_LAUNDER_FIELD_NAMES", "YES"));
            std::set<std::string> oSetSchemaAlreadyVisited;

            /***** find the first placemark *****/
            for (iFeature = 0; iFeature < nFeatures; iFeature++)
            {
                if (poKmlFeature->Type() == kmldom::Type_Document)
                    poKmlFeature =
                        std::static_pointer_cast<kmldom::Document>(m_poKmlLayer)
                            ->get_Feature_array_at(iFeature);
                else if (poKmlFeature->Type() == kmldom::Type_Folder)
                    poKmlFeature =
                        std::static_pointer_cast<kmldom::Folder>(m_poKmlLayer)
                            ->get_Feature_array_at(iFeature);

                if (poKmlFeature->Type() == kmldom::Type_Placemark)
                {
                    PlacemarkPtr poKmlPlacemark = std::static_pointer_cast<kmldom::Placemark>(poKmlFeature);
                    if (!poKmlPlacemark->has_LinearRing() &&
                        !poKmlPlacemark->has_LineString() &&
                        !poKmlPlacemark->has_MultiGeometry() &&
                        !poKmlPlacemark->has_Point() &&
                        !poKmlPlacemark->has_Polygon() &&
                        poKmlPlacemark->has_Camera())
                    {
                        const CameraPtr camera = poKmlPlacemark->get_Camera();
                        if (camera->has_Heading() && !bHasHeading)
                        {
                            bHasHeading = true;
                            OGRFieldDefn oOgrField(m_oFieldConfig.headingfield,
                                                   OFTReal);
                            m_poOgrFeatureDefn->AddFieldDefn(&oOgrField);
                        }
                        if (camera->has_Tilt() && !bHasTilt)
                        {
                            bHasTilt = true;
                            OGRFieldDefn oOgrField(m_oFieldConfig.tiltfield,
                                                   OFTReal);
                            m_poOgrFeatureDefn->AddFieldDefn(&oOgrField);
                        }
                        if (camera->has_Roll() && !bHasRoll)
                        {
                            bHasRoll = true;
                            OGRFieldDefn oOgrField(m_oFieldConfig.rollfield,
                                                   OFTReal);
                            m_poOgrFeatureDefn->AddFieldDefn(&oOgrField);
                        }
                    }

                    if (std::static_pointer_cast<kmldom::feature>(poKmlFeature)->has_ExtendedData())
                    {
                        const ExtendedDataPtr poKmlExtendedData =
                            std::static_pointer_cast<kmldom::feature>(poKmlFeature)->get_ExtendedData();

                        if (poKmlExtendedData->get_SchemaData_array_size() > 0)
                        {
                            const SchemaDataPtr poKmlSchemaData =
                                poKmlExtendedData->get_SchemaData_array_at(0);

                            if (poKmlSchemaData->has_schemaUrl())
                            {
                                std::string oKmlSchemaUrl =
                                    poKmlSchemaData->get_schemaUrl();
                                if (oSetSchemaAlreadyVisited.find(
                                        oKmlSchemaUrl) ==
                                    oSetSchemaAlreadyVisited.end())
                                {
                                    oSetSchemaAlreadyVisited.insert(
                                        oKmlSchemaUrl);
                                    auto schema = m_poOgrDS->FindSchema(
                                        oKmlSchemaUrl.c_str());
                                    if (schema)
                                    {
                                        if (bCanSetKmlSchema && !m_poKmlSchema)
                                        {
                                            m_poKmlSchema = schema;
                                            bCanSetKmlSchema = false;
                                        }
                                        else
                                        {
                                            m_poKmlSchema = nullptr;
                                        }
                                        kml2FeatureDef(
                                            std::move(schema),
                                            m_poOgrFeatureDefn,
                                            m_oMapSimpleFieldNameToOgrFieldIx,
                                            oSetSimpleFields);
                                    }
                                }
                            }
                        }
                        else if (poKmlExtendedData->get_Data_array_size() > 0)
                        {
                            const size_t nDataArraySize =
                                poKmlExtendedData->get_Data_array_size();
                            for (size_t i = 0; i < nDataArraySize; i++)
                            {
                                const DataPtr &data =
                                    poKmlExtendedData->get_Data_array_at(i);
                                if (data->has_name())
                                {
                                    CPLString osName =
                                        std::string(data->get_name());
                                    if (bLaunderFieldNames)
                                        osName = LaunderFieldNames(osName);

                                    int counter = 2;
                                    const std::string osNameRadix = osName;
                                    const CPLString osNameLower =
                                        CPLString(osName).tolower();
                                    if (cpl::contains(oSetSimpleFields,
                                                      osNameLower))
                                        continue;
                                    oSetSimpleFields.insert(osNameLower);

                                    m_oMapSimpleFieldNameToOgrFieldIx
                                        [osNameRadix] =
                                            m_poOgrFeatureDefn->GetFieldCount();

                                    while (m_poOgrFeatureDefn->GetFieldIndex(
                                               osName.c_str()) >= 0)
                                    {
                                        osName = osNameRadix +
                                                 std::to_string(counter);
                                        ++counter;
                                    }

                                    OGRFieldDefn oOgrField(osName, OFTString);
                                    m_poOgrFeatureDefn->AddFieldDefn(
                                        &oOgrField);
                                }
                            }
                        }
                    }
                }
                if (!bHasSnippet &&
                    std::static_pointer_cast<kmldom::feature>(poKmlFeature)->has_Snippet())
                {
                    bHasSnippet = true;
                    OGRFieldDefn oOgrField(m_oFieldConfig.snippetfield,
                                           OFTString);
                    m_poOgrFeatureDefn->AddFieldDefn(&oOgrField);
                }
            }

            iFeature = 0;
        }
    }
}

/******************************************************************************
 OGRLIBKMLLayer Destructor

 Args:          none

 Returns:       nothing

******************************************************************************/

OGRLIBKMLLayer::~OGRLIBKMLLayer()
{
    CPLFree(const_cast<char *>(m_pszName));
    CPLFree(const_cast<char *>(m_pszFileName));
    m_poOgrSRS->Release();

    m_poOgrFeatureDefn->Release();
}

/******************************************************************************
 Method to get the next feature on the layer.

 Args:          none

 Returns:       The next feature, or NULL if there is no more

******************************************************************************/

OGRFeature *OGRLIBKMLLayer::GetNextRawFeature()
{
    OGRFeature *poOgrFeature = nullptr;

    if (!m_poKmlLayer)
        return nullptr;

    /***** loop over the kml features to find the next placemark *****/

    std::string id;
    do
    {
        if (iFeature >= nFeatures)
        {
            m_bAllReadAtLeastOnce = true;
            break;
        }

        /***** get the next kml feature in the container *****/
        elementPtr poKmlFeature = nullptr;
        if (poKmlFeature->Type() == kmldom::Type_Document)
            poKmlFeature =
                std::static_pointer_cast<kmldom::Document>(m_poKmlLayer)
                    ->get_Feature_array_at(iFeature++);
        else if (poKmlFeature->Type() == kmldom::Type_Folder)
            poKmlFeature =
                std::static_pointer_cast<kmldom::Folder>(m_poKmlLayer)
                    ->get_Feature_array_at(iFeature++);

        if (poKmlFeature->has_id())
            id = poKmlFeature->get_id();

        /***** what type of kml feature in the container? *****/
        switch (poKmlFeature->Type())
        {
            case kmldom::Type_Placemark:
                poOgrFeature = kml2feat(
                    std::static_pointer_cast<kmldom::Placemark>(poKmlFeature),
                    m_poOgrDS, this, m_poOgrFeatureDefn, m_poOgrSRS,
                    m_oMapSimpleFieldNameToOgrFieldIx);
                break;

            case kmldom::Type_GroundOverlay:
                if (m_bReadGroundOverlay)
                {
                    poOgrFeature = kmlgroundoverlay2feat(
                        std::static_pointer_cast<kmldom::GroundOverlay>(
                            poKmlFeature),
                        m_poOgrDS, this, m_poOgrFeatureDefn, m_poOgrSRS,
                        m_oMapSimpleFieldNameToOgrFieldIx);
                }
                break;

            default:
                break;
        }
    } while (!poOgrFeature);

    /***** set the FID on the ogr feature *****/
    if (poOgrFeature)
    {
        // If KML id is of the form "layername.number", use number as the FID
        if (!id.empty() && id.size() > m_osSanitizedNCName.size() &&
            id[m_osSanitizedNCName.size()] == '.' &&
            STARTS_WITH(id.c_str(), m_osSanitizedNCName.c_str()))
        {
            auto iFID =
                CPLAtoGIntBig(id.c_str() + m_osSanitizedNCName.size() + 1);
            if (iFID > 0)
            {
                poOgrFeature->SetFID(iFID);
                nFID = std::max(iFID + 1, nFID);
            }
        }
        if (poOgrFeature->GetFID() < 0)
            poOgrFeature->SetFID(nFID++);

        if (bUpdate && !id.empty())
        {
            auto oIter = m_oMapKmlIdToOGRId.find(id);
            if (oIter != m_oMapKmlIdToOGRId.end())
            {
                poOgrFeature->SetFID(oIter->second);
            }
            else
            {
                m_oMapOGRIdToKmlId[poOgrFeature->GetFID()] = id;
                m_oMapKmlIdToOGRId[id] = poOgrFeature->GetFID();
            }
        }
    }

    return poOgrFeature;
}

/************************************************************************/
/*                          ScanAllFeatures()                           */
/************************************************************************/

void OGRLIBKMLLayer::ScanAllFeatures()
{
    if (!m_bAllReadAtLeastOnce)
    {
        const auto iFeatureBackup = iFeature;
        const auto nFIDBackup = nFID;
        while (iFeature < nFeatures &&
               std::unique_ptr<OGRFeature>(GetNextRawFeature()))
        {
            // do nothing
        }
        iFeature = iFeatureBackup;
        nFID = nFIDBackup;
    }
}

/******************************************************************************
 Method to add a feature to a layer.

 Args:          poOgrFeat   pointer to the feature to add

 Returns:       OGRERR_NONE, or OGRERR_UNSUPPORTED_OPERATION of the layer is
                not writable

******************************************************************************/

OGRErr OGRLIBKMLLayer::ICreateFeature(OGRFeature *poOgrFeat)
{
    if (!bUpdate)
        return OGRERR_UNSUPPORTED_OPERATION;

    if (!m_bNew)
    {
        const int idxIdField =
            m_poOgrFeatureDefn->GetFieldIndex(m_oFieldConfig.idfield);
        if (idxIdField >= 0 && poOgrFeat->IsFieldSet(idxIdField))
        {
            ScanAllFeatures();

            if (cpl::contains(m_oMapKmlIdToOGRId,
                              poOgrFeat->GetFieldAsString(idxIdField)))
            {
                CPLError(CE_Failure, CPLE_AppDefined,
                         "A feature with id %s already exists",
                         poOgrFeat->GetFieldAsString(idxIdField));
                return OGRERR_FAILURE;
            }
        }
    }

    OGRGeometry *poGeomBackup = nullptr;
    if (nullptr != m_poCT)
    {
        poGeomBackup = poOgrFeat->StealGeometry();
        if (poGeomBackup)
        {
            auto poWGS84Geom = poGeomBackup->clone();
            poWGS84Geom->transform(m_poCT.get());
            poOgrFeat->SetGeometryDirectly(poWGS84Geom);
        }
    }

    if (m_bRegionBoundsAuto && poOgrFeat->GetGeometryRef() != nullptr &&
        !(poOgrFeat->GetGeometryRef()->IsEmpty()))
    {
        OGREnvelope sEnvelope;
        poOgrFeat->GetGeometryRef()->getEnvelope(&sEnvelope);
        m_dfRegionMinX = std::min(m_dfRegionMinX, sEnvelope.MinX);
        m_dfRegionMinY = std::min(m_dfRegionMinY, sEnvelope.MinY);
        m_dfRegionMaxX = std::max(m_dfRegionMaxX, sEnvelope.MaxX);
        m_dfRegionMaxY = std::max(m_dfRegionMaxY, sEnvelope.MaxY);
    }

    elementPtr poKmlFeature =
        feat2kml(m_poOgrDS, this, poOgrFeat, m_bUseSimpleField);
    if (!poKmlFeature)
        return OGRERR_FAILURE;

    if (poGeomBackup)
        poOgrFeat->SetGeometryDirectly(poGeomBackup);

    if (m_poKmlLayer)
    {
        m_poKmlLayer->Consume(poKmlFeature);
    }
    else
    {
        CPLAssert(m_poKmlUpdate != nullptr);
        CreatePtr poCreate = kmldom::Create::Make();
        elementPtr poContainer;
        if (m_bUpdateIsFolder)
            poContainer = kmldom::Folder::Make();
        else
            poContainer = kmldom::Document::Make();
        poContainer->Consume(kmldom::Field::Create(kmldom::Type_targetId, m_osSanitizedNCName));
        poContainer->Consume(poKmlFeature);
        poCreate->Consume(poContainer);
        m_poKmlUpdate->Consume(poCreate);
    }

    /***** update the layer class count of features  *****/
    if (m_poKmlLayer)
    {
        nFeatures++;

        if (poOgrFeat->GetFID() < 0)
        {
            poOgrFeat->SetFID(nFeatures);
        }
        if (!poKmlFeature->has_id())
        {
            const char *pszId =
                CPLSPrintf("%s." CPL_FRMT_GIB, m_osSanitizedNCName.c_str(),
                           poOgrFeat->GetFID());
            poKmlFeature->Consume(kmldom::Field::Create(kmldom::Type_id, pszId));
        }
        m_oMapOGRIdToKmlId[poOgrFeat->GetFID()] = poKmlFeature->get_id();
        m_oMapKmlIdToOGRId[poKmlFeature->get_id()] = poOgrFeat->GetFID();
    }
    else
    {
        if (poOgrFeat->GetFID() < 0)
        {
            static bool bAlreadyWarned = false;
            if (!bAlreadyWarned)
            {
                bAlreadyWarned = true;
                CPLError(CE_Warning, CPLE_AppDefined,
                         "It is recommended to define a FID when calling "
                         "CreateFeature() in a update document");
            }
        }
        else
        {
            if (!poKmlFeature->has_id())
            {
                const char *pszId =
                    CPLSPrintf("%s." CPL_FRMT_GIB, m_osSanitizedNCName.c_str(),
                               poOgrFeat->GetFID());
                poKmlFeature->Consume(kmldom::Field::Create(kmldom::Type_id, pszId));
            }
        }
    }

    /***** mark as updated *****/
    m_poOgrDS->Updated();

    return OGRERR_NONE;
}

/******************************************************************************
 Method to update a feature to a layer.

 Only work on a NetworkLinkControl/Update.

 Args:          poOgrFeat   pointer to the feature to update

 Returns:       OGRERR_NONE, or OGRERR_UNSUPPORTED_OPERATION of the layer is
                not writable

******************************************************************************/

OGRErr OGRLIBKMLLayer::ISetFeature(OGRFeature *poOgrFeat)
{
    if (!bUpdate)
        return OGRERR_UNSUPPORTED_OPERATION;
    if (poOgrFeat->GetFID() == OGRNullFID)
        return OGRERR_NON_EXISTING_FEATURE;

    if (m_poKmlUpdate)
    {
        elementPtr poKmlFeature =
            feat2kml(m_poOgrDS, this, poOgrFeat, m_bUseSimpleField);

        const ChangePtr poChange = kmldom::Change::Make();
        poChange->Consume(poKmlFeature);
        m_poKmlUpdate->Consume(poChange);

        const char *pszId =
            CPLSPrintf("%s." CPL_FRMT_GIB, m_osSanitizedNCName.c_str(),
                       poOgrFeat->GetFID());
        poKmlFeature->Consume(kmldom::Field::Create(kmldom::Type_targetId, pszId));
    }
    else if (m_poKmlLayer)
    {
        if (DeleteFeature(poOgrFeat->GetFID()) != OGRERR_NONE)
            return OGRERR_NON_EXISTING_FEATURE;
        return ICreateFeature(poOgrFeat);
    }

    /***** mark as updated *****/
    m_poOgrDS->Updated();

    return OGRERR_NONE;
}

/******************************************************************************
 Method to delete a feature to a layer.

 Only work on a NetworkLinkControl/Update.

 Args:          nFID   id of the feature to delete

 Returns:       OGRERR_NONE, or OGRERR_UNSUPPORTED_OPERATION of the layer is
                not writable

******************************************************************************/

OGRErr OGRLIBKMLLayer::DeleteFeature(GIntBig nFIDIn)
{
    if (!bUpdate)
        return OGRERR_UNSUPPORTED_OPERATION;

    if (m_poKmlUpdate)
    {
        DeletePtr poDelete = kmldom::Delete::Make();
        m_poKmlUpdate->Consume(poDelete);
        PlacemarkPtr poKmlPlacemark = kmldom::Placemark::Make();
        poDelete->Consume(poKmlPlacemark);

        const char *pszId =
            CPLSPrintf("%s." CPL_FRMT_GIB, m_osSanitizedNCName.c_str(), nFIDIn);
        poKmlPlacemark->Consume(kmldom::Field::Create(kmldom::Type_targetId, pszId));
    }
    else if (m_poKmlLayer)
    {
        auto oIter = m_oMapOGRIdToKmlId.find(nFIDIn);
        if (oIter == m_oMapOGRIdToKmlId.end())
        {
            ScanAllFeatures();

            oIter = m_oMapOGRIdToKmlId.find(nFIDIn);
            if (oIter == m_oMapOGRIdToKmlId.end())
                return OGRERR_NON_EXISTING_FEATURE;
        }
        const auto &osKmlId = oIter->second;

        bool bDeleted = false;

        if (m_poKmlLayer->Type() == kmldom::Type_Document)
        {
            DocumentPtr tmpDoc =
                std::static_pointer_cast<kmldom::Document>(m_poKmlLayer);

            for (size_t i = 0; i < tmpDoc->get_Feature_array_size(); ++i)
            {
                elementPtr poFeature = tmpDoc->get_Feature_array_at(i);

                if (!poFeature->has_id())
                    continue;

                if (poFeature->get_id() != osKmlId)
                    continue;

                tmpDoc->delete_Feature_array_at(i);

                bDeleted = true;
                break;
            }
        }
        else if (m_poKmlLayer->Type() == kmldom::Type_Document)
        {
            FolderPtr tmpFolder =
                std::static_pointer_cast<kmldom::Folder>(m_poKmlLayer);

            for (size_t i = 0; i < tmpFolder->get_Feature_array_size(); ++i)
            {
                elementPtr poFeature = tmpFolder->get_Feature_array_at(i);

                if (!poFeature->has_id())
                    continue;

                if (poFeature->get_id() != osKmlId)
                    continue;

                tmpFolder->delete_Feature_array_at(i);

                bDeleted = true;
                break;
            }
        }

        if (!bDeleted)
        {
            return OGRERR_NON_EXISTING_FEATURE;
        }

        if (m_poKmlLayer->Type() == kmldom::Type_Document)
            nFeatures = static_cast<int>(
                std::static_pointer_cast<kmldom::Document>(m_poKmlLayer)
                    ->get_Feature_array_size());
        else if (m_poKmlLayer->Type() == kmldom::Type_Folder)
            nFeatures = static_cast<int>(
                std::static_pointer_cast<kmldom::Folder>(m_poKmlLayer)
                    ->get_Feature_array_size());

        m_oMapKmlIdToOGRId.erase(osKmlId);
        m_oMapOGRIdToKmlId.erase(oIter);
    }

    /***** mark as updated *****/
    m_poOgrDS->Updated();

    return OGRERR_NONE;
}

/******************************************************************************
 Method to get the number of features on the layer.

 Args:          bForce      no effect as of now

 Returns:       the number of features on the layer

 Note:          the result can include links, folders and other items that are
                not supported by OGR

******************************************************************************/

GIntBig OGRLIBKMLLayer::GetFeatureCount(int bForce)
{
    if (m_poFilterGeom != nullptr || m_poAttrQuery != nullptr)
    {
        return static_cast<int>(OGRLayer::GetFeatureCount(bForce));
    }

    if (!m_poKmlLayer)
        return 0;

    int count = 0;
    size_t nKmlFeatures = 0;

    if (m_poKmlLayer->Type() == kmldom::Type_Document)
        nKmlFeatures = std::static_pointer_cast <
                       kmldom::Document>(m_poKmlLayer)->get_Feature_array_size();
    else if (m_poKmlLayer->Type() == kmldom::Type_Folder)
        nKmlFeatures = std::static_pointer_cast <
                       kmldom::Folder>(m_poKmlLayer)->get_Feature_array_size();

    /***** loop over the kml features in the container *****/
    elementPtr poKmlFeature = nullptr;

    for (size_t iKmlFeature = 0; iKmlFeature < nKmlFeatures; iKmlFeature++)
    {
        if (m_poKmlLayer->Type() == kmldom::Type_Document)
            poKmlFeature =
                std::static_pointer_cast<kmldom::Document>(m_poKmlLayer)
                    ->get_Feature_array_at(iKmlFeature);
        else if (m_poKmlLayer->Type() == kmldom::Type_Folder)
            poKmlFeature =
                std::static_pointer_cast<kmldom::Folder>(m_poKmlLayer)
                    ->get_Feature_array_at(iKmlFeature);

        /***** what type of kml feature? *****/
        switch (poKmlFeature->Type())
        {
            case kmldom::Type_Placemark:
                count++;
                break;

            case kmldom::Type_GroundOverlay:
                if (m_bReadGroundOverlay)
                    count++;
                break;

            default:
                break;
        }
    }

    return count;
}

/******************************************************************************
 IGetExtent()

 Args:          psExtent    pointer to the Envelope to store the result in
                bForce      no effect as of now

 Returns:       nothing

******************************************************************************/

OGRErr OGRLIBKMLLayer::IGetExtent(int iGeomField, OGREnvelope *psExtent,
                                  bool bForce)
{
    BboxPtr oKmlBbox;

    if (m_poKmlLayer)
    {
        oKmlBbox = kmlconvenience::Bbox::Make(m_poKmlLayer);
        if (oKmlBbox != nullptr)
        {
            psExtent->MinX = oKmlBbox->get_west();
            psExtent->MinY = oKmlBbox->get_south();
            psExtent->MaxX = oKmlBbox->get_east();
            psExtent->MaxY = oKmlBbox->get_north();

            return OGRERR_NONE;
        }
    }

    return OGRLayer::IGetExtent(iGeomField, psExtent, bForce);
}

/******************************************************************************
 Method to create a field on a layer.

 Args:          poField     pointer to the Field Definition to add
                bApproxOK   no effect as of now

 Returns:       OGRERR_NONE on success or OGRERR_UNSUPPORTED_OPERATION if the
                layer is not writable

******************************************************************************/

OGRErr OGRLIBKMLLayer::CreateField(const OGRFieldDefn *poField, int bApproxOK)
{
    if (!bUpdate)
        return OGRERR_UNSUPPORTED_OPERATION;

    if (m_bUseSimpleField)
    {
        SimpleFieldPtr poKmlSimpleField = nullptr;

        if ((poKmlSimpleField =
                 FieldDef2kml(poField,
                              CPL_TO_BOOL(bApproxOK), m_oFieldConfig)))
        {
            if (!m_poKmlSchema)
            {
                /***** Create a new schema *****/
                m_poKmlSchema = kmldom::Schema::Make();

                /***** Set the id on the new schema *****/
                std::string oKmlSchemaID = m_osSanitizedNCName;
                oKmlSchemaID.append(".schema");
                m_poKmlSchema->Consume(
                    kmldom::Field::Create(kmldom::Type_id, oKmlSchemaID));
            }

            m_poKmlSchema->Consume(poKmlSimpleField);
        }
    }

    m_poOgrFeatureDefn->AddFieldDefn(poField);

    /***** mark as updated *****/
    m_poOgrDS->Updated();

    return OGRERR_NONE;
}

/******************************************************************************
 Method to write the datasource to disk.

 Args:      none

 Returns    nothing

******************************************************************************/

OGRErr OGRLIBKMLLayer::SyncToDisk()
{
    m_poOgrDS->FlushCache(false);
    return OGRERR_NONE;
}

/******************************************************************************
 Method to get a layers style table.

 Args:          none

 Returns:       pointer to the layers style table, or NULL if it does
                not have one

******************************************************************************/

OGRStyleTable *OGRLIBKMLLayer::GetStyleTable()
{
    return m_poStyleTable;
}

/******************************************************************************
 Method to write a style table to a layer.

 Args:          poStyleTable    pointer to the style table to add

 Returns:       nothing

 Note: This method assumes ownership of the style table.
******************************************************************************/

void OGRLIBKMLLayer::SetStyleTableDirectly(OGRStyleTable *poStyleTable)
{
    if (!bUpdate || !m_poKmlLayer)
        return;

    if (m_poStyleTable)
        delete m_poStyleTable;

    m_poStyleTable = poStyleTable;

    if (m_poKmlLayer->Type() == kmldom::Type_Document)
    {
        /***** delete all the styles *****/
        DocumentPtr poKmlDocument =
            std::static_pointer_cast<kmldom::Document>(m_poKmlLayer);
        const int nKmlStyles =
            static_cast<int>(poKmlDocument->get_Schema_array_size());

        for (int iKmlStyle = nKmlStyles - 1; iKmlStyle >= 0; iKmlStyle--)
        {
            poKmlDocument->delete_StyleSelector_array_at(iKmlStyle);
        }

        /***** add the new style table to the document *****/
        styletable2kml(poStyleTable, poKmlDocument);
    }

    /***** mark as updated *****/
    m_poOgrDS->Updated();
}

/******************************************************************************
 Method to write a style table to a layer.

 Args:          poStyleTable    pointer to the style table to add

 Returns:       nothing

 Note:  This method copies the style table, and the user will still be
        responsible for its destruction.
******************************************************************************/

void OGRLIBKMLLayer::SetStyleTable(OGRStyleTable *poStyleTable)
{
    if (!bUpdate || !m_poKmlLayer)
        return;

    if (poStyleTable)
        SetStyleTableDirectly(poStyleTable->Clone());
    else
        SetStyleTableDirectly(nullptr);
}

/******************************************************************************
 Test if capability is available.

 Args:          pszCap  layer capability name to test

 Returns:       True if the layer supports the capability, otherwise false

******************************************************************************/

bool OGRLIBKMLLayer::TestCapability(const char *pszCap) const
{
    bool result = FALSE;

    // TODO(schwehr): The false statements are weird.
    if (EQUAL(pszCap, OLCRandomRead))
        result = TRUE;
    else if (EQUAL(pszCap, OLCSequentialWrite))
        result = bUpdate;
    else if (EQUAL(pszCap, OLCRandomWrite))
    {
        if (m_poKmlLayer->Type() == kmldom::Type_Document)
            result = bUpdate &&
                     (m_poKmlUpdate ||
                      (m_poKmlLayer &&
                       (std::static_pointer_cast<kmldom::Document>(m_poKmlLayer)
                                ->get_Feature_array_size() == 0 ||
                        std::static_pointer_cast<kmldom::Document>(m_poKmlLayer)
                            ->get_Feature_array_at(0)
                            ->has_id())));
        else if (m_poKmlLayer->Type() == kmldom::Type_Folder)
            result = bUpdate &&
                     (m_poKmlUpdate ||
                      (m_poKmlLayer &&
                       (std::static_pointer_cast<kmldom::Folder>(m_poKmlLayer)
                                ->get_Feature_array_size() == 0 ||
                        std::static_pointer_cast<kmldom::Folder>(m_poKmlLayer)
                            ->get_Feature_array_at(0)
                            ->has_id())));
    }
    else if (EQUAL(pszCap, OLCFastFeatureCount))
        result = FALSE;
    else if (EQUAL(pszCap, OLCFastSetNextByIndex))
        result = FALSE;
    else if (EQUAL(pszCap, OLCCreateField))
        result = bUpdate;
    else if (EQUAL(pszCap, OLCDeleteFeature))
    {
        if (m_poKmlLayer->Type() == kmldom::Type_Document)
            result = bUpdate &&
                     (m_poKmlUpdate ||
                      (m_poKmlLayer &&
                       (std::static_pointer_cast<kmldom::Document>(m_poKmlLayer)
                                ->get_Feature_array_size() == 0 ||
                        std::static_pointer_cast<kmldom::Document>(m_poKmlLayer)
                            ->get_Feature_array_at(0)
                            ->has_id())));
        else if (m_poKmlLayer->Type() == kmldom::Type_Folder)
            result = bUpdate &&
                     (m_poKmlUpdate ||
                      (m_poKmlLayer &&
                       (std::static_pointer_cast<kmldom::Folder>(m_poKmlLayer)
                                ->get_Feature_array_size() == 0 ||
                        std::static_pointer_cast<kmldom::Folder>(m_poKmlLayer)
                            ->get_Feature_array_at(0)
                            ->has_id())));
    }
    else if (EQUAL(pszCap, OLCStringsAsUTF8))
        result = TRUE;
    else if (EQUAL(pszCap, OLCZGeometries))
        result = TRUE;

    return result;
}

/************************************************************************/
/*                         LaunderFieldNames()                          */
/************************************************************************/

CPLString OGRLIBKMLLayer::LaunderFieldNames(CPLString osName)
{
    CPLString osLaunderedName;
    for (int i = 0; i < static_cast<int>(osName.size()); i++)
    {
        const char ch = osName[i];
        if ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') ||
            (ch >= 'A' && ch <= 'Z') || (ch == '_'))
            osLaunderedName += ch;
        else
            osLaunderedName += "_";
    }
    return osLaunderedName;
}

/************************************************************************/
/*                             SetLookAt()                              */
/************************************************************************/

void OGRLIBKMLLayer::SetLookAt(const char *pszLookatLongitude,
                               const char *pszLookatLatitude,
                               const char *pszLookatAltitude,
                               const char *pszLookatHeading,
                               const char *pszLookatTilt,
                               const char *pszLookatRange,
                               const char *pszLookatAltitudeMode)
{
    LookAtPtr lookAt = kmldom::LookAt::Make();
    kmldom::LatitudePtr lat = kmldom::Latitude::Make();
    lat->Consume(kmldom::Field::Create(kmldom::Type_value, pszLookatLatitude));
    lookAt->Consume(lat);
    kmldom::LongitudePtr lon = kmldom::Longitude::Make();
    lon->Consume(kmldom::Field::Create(kmldom::Type_value, pszLookatLongitude));
    lookAt->Consume(lon);
    if (pszLookatAltitude != nullptr)
    {
        kmldom::AltitudePtr alt = kmldom::Altitude::Make();
        alt->Consume(
            kmldom::Field::Create(kmldom::Type_value, pszLookatAltitude));
        lookAt->Consume(alt);
    }
    if (pszLookatHeading != nullptr)
    {
        kmldom::HeadingPtr head = kmldom::Heading::Make();
        head->Consume(
            kmldom::Field::Create(kmldom::Type_value, pszLookatHeading));
        lookAt->Consume(head);
    }
    if (pszLookatTilt != nullptr)
    {
        double dfTilt = CPLAtof(pszLookatTilt);
        if (dfTilt >= 0 && dfTilt <= 90)
        {
            kmldom::TiltPtr tilt = kmldom::Tilt::Make();
            tilt->Consume(
                kmldom::Field::Create(kmldom::Type_value, pszLookatTilt));
            lookAt->Consume(tilt);
        }
        else
            CPLError(CE_Warning, CPLE_AppDefined, "Invalid value for tilt: %s",
                     pszLookatTilt);
    }
    kmldom::RangePtr range = kmldom::Range::Make();
    range->Consume(kmldom::Field::Create(kmldom::Type_value, pszLookatRange));
    lookAt->Consume(range);
    if (pszLookatAltitudeMode != nullptr)
    {
        int isGX = FALSE;
        const int iAltitudeMode =
            kmlAltitudeModeFromString(pszLookatAltitudeMode, isGX);
        if (iAltitudeMode != kmldom::kmlALTITUDEMODE_CLAMPTOGROUND &&
            pszLookatAltitude == nullptr)
        {
            CPLError(CE_Warning, CPLE_AppDefined,
                     "Lookat altitude should be present for altitudeMode = %s",
                     pszLookatAltitudeMode);
        }
        else if (isGX)
        {
            kmldom::GxAltitudeModePtr altMode = kmldom::GxAltitudeMode::Make();
            altMode->Consume(altMode->CreateEnumField(iAltitudeMode));
            lookAt->Consume(altMode);
        }
        else
        {
            kmldom::AltitudeModePtr altMode = kmldom::AltitudeMode::Make();
            altMode->Consume(altMode->CreateEnumField(iAltitudeMode));
            lookAt->Consume(altMode);
        }
    }

    m_poKmlLayer->Consume(lookAt);
}

/************************************************************************/
/*                             SetCamera()                              */
/************************************************************************/

void OGRLIBKMLLayer::SetCamera(const char *pszCameraLongitude,
                               const char *pszCameraLatitude,
                               const char *pszCameraAltitude,
                               const char *pszCameraHeading,
                               const char *pszCameraTilt,
                               const char *pszCameraRoll,
                               const char *pszCameraAltitudeMode)
{
    int isGX = FALSE;
    int iAltitudeMode = kmlAltitudeModeFromString(pszCameraAltitudeMode, isGX);
    if (isGX == FALSE && iAltitudeMode == kmldom::kmlALTITUDEMODE_CLAMPTOGROUND)
    {
        CPLError(CE_Warning, CPLE_AppDefined,
                 "Camera altitudeMode should be different from %s",
                 pszCameraAltitudeMode);
        return;
    }
    CameraPtr camera = kmldom::Camera::Make();
    kmldom::LatitudePtr lat = kmldom::Latitude::Make();
    lat->Consume(kmldom::Field::Create(kmldom::Type_value, pszCameraLatitude));
    camera->Consume(lat);
    kmldom::LongitudePtr lon = kmldom::Longitude::Make();
    lon->Consume(kmldom::Field::Create(kmldom::Type_value, pszCameraLongitude));
    camera->Consume(lon);
    kmldom::AltitudePtr alt = kmldom::Altitude::Make();
    alt->Consume(kmldom::Field::Create(kmldom::Type_value, pszCameraAltitude));
    camera->Consume(alt);

    if (pszCameraHeading != nullptr)
    {
        kmldom::HeadingPtr head = kmldom::Heading::Make();
        head->Consume(
            kmldom::Field::Create(kmldom::Type_value, pszCameraHeading));
        camera->Consume(head);
    }

    if (pszCameraTilt != nullptr)
    {
        double dfTilt = CPLAtof(pszCameraTilt);
        if (dfTilt >= 0 && dfTilt <= 90)
        {
            kmldom::TiltPtr tilt = kmldom::Tilt::Make();
            tilt->Consume(
                kmldom::Field::Create(kmldom::Type_value, pszCameraTilt));
            camera->Consume(tilt);
        }
        else
            CPLError(CE_Warning, CPLE_AppDefined, "Invalid value for tilt: %s",
                     pszCameraTilt);
    }

    if (pszCameraRoll != nullptr)
    {
        kmldom::RollPtr roll = kmldom::Roll::Make();
        roll->Consume(kmldom::Field::Create(kmldom::Type_value, pszCameraRoll));
        camera->Consume(roll);
    }

    if (isGX)
    {
        kmldom::GxAltitudeModePtr altMode = kmldom::GxAltitudeMode::Make();
        altMode->Consume(altMode->CreateEnumField(iAltitudeMode));
        camera->Consume(altMode);
    }
    else
    {
        kmldom::AltitudeModePtr altMode = kmldom::AltitudeMode::Make();
        altMode->Consume(altMode->CreateEnumField(iAltitudeMode));
        camera->Consume(altMode);
    }

    m_poKmlLayer->Consume(camera);
}

/************************************************************************/
/*                           SetWriteRegion()                           */
/************************************************************************/

void OGRLIBKMLLayer::SetWriteRegion(double dfMinLodPixels,
                                    double dfMaxLodPixels,
                                    double dfMinFadeExtent,
                                    double dfMaxFadeExtent)
{
    m_bWriteRegion = true;
    m_bRegionBoundsAuto = true;
    m_dfRegionMinLodPixels = dfMinLodPixels;
    m_dfRegionMaxLodPixels = dfMaxLodPixels;
    m_dfRegionMinFadeExtent = dfMinFadeExtent;
    m_dfRegionMaxFadeExtent = dfMaxFadeExtent;
}

/************************************************************************/
/*                          SetRegionBounds()                           */
/************************************************************************/

void OGRLIBKMLLayer::SetRegionBounds(double dfMinX, double dfMinY,
                                     double dfMaxX, double dfMaxY)
{
    m_bRegionBoundsAuto = false;
    m_dfRegionMinX = dfMinX;
    m_dfRegionMinY = dfMinY;
    m_dfRegionMaxX = dfMaxX;
    m_dfRegionMaxY = dfMaxY;
}

/************************************************************************/
/*                              Finalize()                              */
/************************************************************************/

void OGRLIBKMLLayer::Finalize(DocumentPtr poKmlDocument)
{
    if (m_bWriteRegion && m_dfRegionMinX < m_dfRegionMaxX)
    {
        RegionPtr region = kmldom::Region::Make();

        LatLonAltBoxPtr box = kmldom::LatLonAltBox::Make();
        kmldom::WestPtr west = kmldom::West::Make();
        west->Consume(kmldom::Field::Create(kmldom::Type_value,
                                            m_dfRegionMinX));
        kmldom::EastPtr east = kmldom::East::Make();
        east->Consume(kmldom::Field::Create(kmldom::Type_value,
                                            m_dfRegionMaxX));
        kmldom::SouthPtr south = kmldom::South::Make();
        south->Consume(kmldom::Field::Create(kmldom::Type_value,
                                             m_dfRegionMinY));
        kmldom::NorthPtr north = kmldom::North::Make();
        north->Consume(kmldom::Field::Create(kmldom::Type_value,
                                             m_dfRegionMaxY));
        box->Consume(north);
        box->Consume(east);
        box->Consume(south);
        box->Consume(west);
        region->Consume(box);

        LodPtr lod = kmldom::Lod::Make();
        kmldom::MinLodPixelsPtr minLod = kmldom::MinLodPixels::Make();
        minLod->Consume(
            kmldom::Field::Create(kmldom::Type_value, m_dfRegionMinLodPixels));
        lod->Consume(minLod);
        kmldom::MaxLodPixelsPtr maxLod = kmldom::MaxLodPixels::Make();
        maxLod->Consume(kmldom::Field::Create(
            kmldom::Type_value, m_dfRegionMaxLodPixels));
        lod->Consume(maxLod);
        if ((m_dfRegionMinFadeExtent != 0 || m_dfRegionMaxFadeExtent != 0) &&
            m_dfRegionMinFadeExtent + m_dfRegionMaxFadeExtent <
                m_dfRegionMaxLodPixels - m_dfRegionMinLodPixels)
        {
            kmldom:: MinFadeExtentPtr minFade= kmldom::MinFadeExtent::Make();
            minFade->Consume(kmldom::Field::Create(
                kmldom::Type_value, m_dfRegionMinFadeExtent));
            kmldom::MaxFadeExtentPtr maxFade = kmldom::MaxFadeExtent::Make();
            maxFade->Consume(kmldom::Field::Create(
                kmldom::Type_value, m_dfRegionMaxFadeExtent));
            lod->Consume(maxFade);
            lod->Consume(minFade);
        }

        region->Consume(lod);
        m_poKmlLayer->Consume(region);
    }

    createkmlliststyle(GetName(), m_poKmlLayer,
                       poKmlDocument, osListStyleType,
                       osListStyleIconHref);
}

/************************************************************************/
/*                           LIBKMLSetVec2()                            */
/************************************************************************/

static void LIBKMLSetVec2(elementPtr vec2, const char *pszX,
                          const char *pszY, const char *pszXUnits,
                          const char *pszYUnits)
{
    vec2->Consume(kmldom::Field::Create(kmldom::Type_x, pszX));
    vec2->Consume(kmldom::Field::Create(kmldom::Type_y, pszY));
    const double dfX = CPLAtof(pszX);
    const double dfY = CPLAtof(pszY);
    if (dfX <= 1 && dfY <= 1)
    {
        if (pszXUnits == nullptr)
            pszXUnits = "fraction";
        if (pszYUnits == nullptr)
            pszYUnits = "fraction";
    }
    else
    {
        if (pszXUnits == nullptr)
            pszXUnits = "pixels";
        if (pszYUnits == nullptr)
            pszYUnits = "pixels";
    }
    vec2->Consume(kmldom::Field::Create(kmldom::Type_xUnits, pszXUnits));
    vec2->Consume(kmldom::Field::Create(kmldom::Type_yUnits, pszYUnits));
}

/************************************************************************/
/*                          SetScreenOverlay()                          */
/************************************************************************/

void OGRLIBKMLLayer::SetScreenOverlay(
    const char *pszSOHref, const char *pszSOName, const char *pszSODescription,
    const char *pszSOOverlayX, const char *pszSOOverlayY,
    const char *pszSOOverlayXUnits, const char *pszSOOverlayYUnits,
    const char *pszSOScreenX, const char *pszSOScreenY,
    const char *pszSOScreenXUnits, const char *pszSOScreenYUnits,
    const char *pszSOSizeX, const char *pszSOSizeY, const char *pszSOSizeXUnits,
    const char *pszSOSizeYUnits)
{
    ScreenOverlayPtr so = kmldom::ScreenOverlay::Make();

    if (pszSOName != nullptr)
        so->Consume(kmldom::Field::Create(kmldom::Type_name, pszSOName));
    if (pszSODescription != nullptr)
        so->Consume(kmldom::Field::Create(kmldom::Type_Description, pszSODescription));

    IconPtr icon = kmldom::Icon::Make();
    kmldom::HrefPtr href = kmldom::Href::Make();
    href->Consume(kmldom::Field::Create(kmldom::Type_value, pszSOHref));
    icon->Consume(href);
    so->Consume(icon);

    if (pszSOOverlayX != nullptr && pszSOOverlayY != nullptr)
    {
        kmldom::OverlayXYPtr overlayxy = kmldom::OverlayXY::Make();
        LIBKMLSetVec2(overlayxy, pszSOOverlayX, pszSOOverlayY,
                      pszSOOverlayXUnits, pszSOOverlayYUnits);
        so->Consume(overlayxy);
    }

    if (pszSOScreenX != nullptr && pszSOScreenY != nullptr)
    {
        kmldom::ScreenXYPtr screenxy = kmldom::ScreenXY::Make();
        LIBKMLSetVec2(screenxy, pszSOScreenX, pszSOScreenY, pszSOScreenXUnits,
                      pszSOScreenYUnits);
        so->Consume(screenxy);
    }
    else
    {
        kmldom::ScreenXYPtr screenxy = kmldom::ScreenXY::Make();
        LIBKMLSetVec2(screenxy, "0.05", "0.05", nullptr, nullptr);
        so->Consume(screenxy);
    }

    if (pszSOSizeX != nullptr && pszSOSizeY != nullptr)
    {
        kmldom::SizePtr sizexy = kmldom::Size::Make();
        LIBKMLSetVec2(sizexy, pszSOSizeX, pszSOSizeY, pszSOSizeXUnits,
                      pszSOSizeYUnits);
        so->Consume(sizexy);
    }

    m_poKmlLayer->Consume(so);
}

/************************************************************************/
/*                            SetListStyle()                            */
/************************************************************************/

void OGRLIBKMLLayer::SetListStyle(const char *pszListStyleType,
                                  const char *pszListStyleIconHref)
{
    osListStyleType = pszListStyleType ? pszListStyleType : "";
    osListStyleIconHref = pszListStyleIconHref ? pszListStyleIconHref : "";
}

/************************************************************************/
/*                             GetDataset()                             */
/************************************************************************/

GDALDataset *OGRLIBKMLLayer::GetDataset()
{
    return m_poOgrDS;
}
