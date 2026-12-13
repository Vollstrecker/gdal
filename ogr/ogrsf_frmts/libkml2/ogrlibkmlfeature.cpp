/******************************************************************************
 *
 * Project:  KML Translator
 * Purpose:  Implements OGRLIBKMLDriver
 * Author:   Brian Case, rush at winkey dot org
 *
 ******************************************************************************
 * Copyright (c) 2010, Brian Case
 * Copyright (c) 2014, Even Rouault <even dot rouault at spatialys.com>
 *
 * SPDX-License-Identifier: MIT
 *****************************************************************************/

#include "libkml_headers.h"
#include "ogrlibkmlfeature.h"

#include "gdal.h"
#include "ogr_geometry.h"
#include "ogr_libkml.h"
#include "ogrlibkmlfield.h"
#include "ogrlibkmlfeaturestyle.h"
#include "ogrlibkmlgeometry.h"
#include "ogrsf_frmts.h"

using kmldom::AliasPtr;
using kmldom::CameraPtr;
using kmldom::elementPtr;
using kmldom::GroundOverlayPtr;
using kmldom::IconPtr;
using kmldom::ImagePyramidPtr;
using kmldom::LinkPtr;
using kmldom::LocationPtr;
using kmldom::ModelPtr;
using kmldom::NetworkLinkPtr;
using kmldom::OrientationPtr;
using kmldom::PhotoOverlayPtr;
using kmldom::PlacemarkPtr;
using kmldom::ResourceMapPtr;
using kmldom::ScalePtr;
using kmldom::ViewVolumePtr;

static CameraPtr feat2kmlcamera(const struct fieldconfig &oFC, int iHeading,
                                int iTilt, int iRoll, OGRFeature *poOgrFeat)
{
    const int iCameraLongitudeField =
        poOgrFeat->GetFieldIndex(oFC.camera_longitude_field);
    const int iCameraLatitudeField =
        poOgrFeat->GetFieldIndex(oFC.camera_latitude_field);
    const int iCameraAltitudeField =
        poOgrFeat->GetFieldIndex(oFC.camera_altitude_field);
    const int iCameraAltitudeModeField =
        poOgrFeat->GetFieldIndex(oFC.camera_altitudemode_field);

    const bool bNeedCamera =
        iCameraLongitudeField >= 0 &&
        poOgrFeat->IsFieldSetAndNotNull(iCameraLongitudeField) &&
        iCameraLatitudeField >= 0 &&
        poOgrFeat->IsFieldSetAndNotNull(iCameraLatitudeField) &&
        ((iHeading >= 0 && poOgrFeat->IsFieldSetAndNotNull(iHeading)) ||
         (iTilt >= 0 && poOgrFeat->IsFieldSetAndNotNull(iTilt)) ||
         (iRoll >= 0 && poOgrFeat->IsFieldSetAndNotNull(iRoll)));

    if (!bNeedCamera)
        return nullptr;

    CameraPtr const camera = kmldom::Camera::Make();
    kmldom::LatitudePtr lat = kmldom::Latitude::Make();
    lat->Consume(kmldom::Field::Create(
        kmldom::Type_value, iCameraLatitudeField));
    camera->Consume(lat);
    kmldom::LongitudePtr lon = kmldom::Longitude::Make();
    lon->Consume(kmldom::Field::Create(
        kmldom::Type_value,
        iCameraLongitudeField));
    camera->Consume(lon);
    
    if (iCameraAltitudeModeField >= 0 &&
        poOgrFeat->IsFieldSetAndNotNull(iCameraAltitudeModeField))
    {
        kmldom::AltitudeModePtr altMode = kmldom::AltitudeMode::Make();
        altMode->Consume(kmldom::Field::Create(
            kmldom::Type_value,
            iCameraAltitudeModeField));
        camera->Consume(altMode);
    }
    else if (CPLTestBool(
                 CPLGetConfigOption("LIBKML_STRICT_COMPLIANCE", "TRUE")))
    {
        CPLError(CE_Warning, CPLE_AppDefined,
                 "Camera should define altitudeMode != 'clampToGround'");
    }

    if (iCameraAltitudeField >= 0 &&
        poOgrFeat->IsFieldSetAndNotNull(iCameraAltitudeField))
    {
        kmldom::AltitudePtr alt = kmldom::Altitude::Make();
        alt->Consume(kmldom::Field::Create(
            kmldom::Type_value, iCameraAltitudeField));
        camera->Consume(alt);
    }
    else if (CPLTestBool(
                 CPLGetConfigOption("LIBKML_STRICT_COMPLIANCE", "TRUE")))
    {
        CPLError(CE_Warning, CPLE_AppDefined,
                 "Camera should have an altitude/Z");
        kmldom::AltitudePtr alt = kmldom::Altitude::Make();
        alt->Consume(kmldom::Field::Create(
            kmldom::Type_value, "0.0"));
        camera->Consume(alt);
    }

    if (iHeading >= 0 && poOgrFeat->IsFieldSetAndNotNull(iHeading))
    {
        kmldom::HeadingPtr heading = kmldom::Heading::Make();
        heading->Consume(kmldom::Field::Create(
            kmldom::Type_value, iHeading));
        camera->Consume(heading);
    }
    if (iTilt >= 0 && poOgrFeat->IsFieldSetAndNotNull(iTilt))
    {
        kmldom::TiltPtr tilt = kmldom::Tilt::Make();
        tilt->Consume(kmldom::Field::Create(
            kmldom::Type_value, iTilt));
        camera->Consume(tilt);
    }
    if (iRoll >= 0 && poOgrFeat->IsFieldSetAndNotNull(iRoll))
    {
        kmldom::RollPtr roll = kmldom::Roll::Make();
        roll->Consume(kmldom::Field::Create(
            kmldom::Type_value, iRoll));
        camera->Consume(roll);
    }

    return camera;
}

/************************************************************************/
/*                    OGRLIBKMLReplaceXYLevelInURL()                    */
/************************************************************************/

static CPLString OGRLIBKMLReplaceLevelXYInURL(const char *pszURL, int level,
                                              int x, int y)
{
    CPLString osRet(pszURL);
    size_t nPos = osRet.find("$[level]");
    osRet = osRet.substr(0, nPos) + CPLSPrintf("%d", level) +
            osRet.substr(nPos + strlen("$[level]"));

    nPos = osRet.find("$[x]");
    osRet = osRet.substr(0, nPos) + CPLSPrintf("%d", x) +
            osRet.substr(nPos + strlen("$[x]"));

    nPos = osRet.find("$[y]");
    osRet = osRet.substr(0, nPos) + CPLSPrintf("%d", y) +
            osRet.substr(nPos + strlen("$[y]"));

    return osRet;
}

/************************************************************************/
/*                              IsPowerOf2                              */
/************************************************************************/

static bool IsPowerOf2(int nVal)
{
    if (nVal < 1)
        return false;

    const unsigned int nTmp = static_cast<unsigned int>(nVal);

    return (nTmp & (nTmp - 1)) == 0;
}

/************************************************************************/
/*                     OGRLIBKMLGetMaxDimensions()                      */
/************************************************************************/

static void OGRLIBKMLGetMaxDimensions(const char *pszURL, int nTileSize,
                                      int *panMaxWidth, int *panMaxHeight)
{
    VSIStatBufL sStat;
    int nMaxLevel = 0;
    *panMaxWidth = 0;
    *panMaxHeight = 0;
    while (true)
    {
        CPLString osURL = OGRLIBKMLReplaceLevelXYInURL(pszURL, nMaxLevel, 0, 0);
        if (strstr(osURL, ".kmz/"))
            osURL = "/vsizip/" + osURL;
        if (VSIStatL(osURL, &sStat) == 0)
            nMaxLevel++;
        else
        {
            if (nMaxLevel == 0)
                return;
            break;
        }
    }
    nMaxLevel--;

    {
        int i = 0;  // Used after for.
        for (;; i++)
        {
            CPLString osURL =
                OGRLIBKMLReplaceLevelXYInURL(pszURL, nMaxLevel, i + 1, 0);
            if (strstr(osURL, ".kmz/"))
                osURL = "/vsizip/" + osURL;
            if (VSIStatL(osURL, &sStat) != 0)
                break;
        }
        *panMaxWidth = (i + 1) * nTileSize;
    }

    int i = 0;  // Used after for.
    for (;; i++)
    {
        CPLString osURL =
            OGRLIBKMLReplaceLevelXYInURL(pszURL, nMaxLevel, 0, i + 1);
        if (strstr(osURL, ".kmz/"))
            osURL = "/vsizip/" + osURL;
        if (VSIStatL(osURL, &sStat) != 0)
            break;
    }
    *panMaxHeight = (i + 1) * nTileSize;
}

/************************************************************************/
/*                              feat2kml()                              */
/************************************************************************/

elementPtr feat2kml(OGRLIBKMLDataSource *poOgrDS, OGRLIBKMLLayer *poOgrLayer,
                    OGRFeature *poOgrFeat, int bUseSimpleField)
{
    elementPtr poKmlFeature = nullptr;
    const auto &oFC = poOgrLayer->GetFieldConfig();

    /***** geometry *****/
    OGRGeometry *poOgrGeom = poOgrFeat->GetGeometryRef();
    const int iHeading = poOgrFeat->GetFieldIndex(oFC.headingfield);
    const int iTilt = poOgrFeat->GetFieldIndex(oFC.tiltfield);
    const int iRoll = poOgrFeat->GetFieldIndex(oFC.rollfield);
    const int iModel = poOgrFeat->GetFieldIndex(oFC.modelfield);
    const int iNetworkLink = poOgrFeat->GetFieldIndex(oFC.networklinkfield);
    const int iPhotoOverlay = poOgrFeat->GetFieldIndex(oFC.photooverlayfield);
    CameraPtr camera = nullptr;

    // PhotoOverlay.
    if (iPhotoOverlay >= 0 && poOgrFeat->IsFieldSetAndNotNull(iPhotoOverlay) &&
        poOgrGeom != nullptr && !poOgrGeom->IsEmpty() &&
        wkbFlatten(poOgrGeom->getGeometryType()) == wkbPoint &&
        (camera = feat2kmlcamera(oFC, iHeading, iTilt, iRoll, poOgrFeat)))
    {
        const int iLeftFovField = poOgrFeat->GetFieldIndex(oFC.leftfovfield);
        const int iRightFovField = poOgrFeat->GetFieldIndex(oFC.rightfovfield);
        const int iBottomFovField =
            poOgrFeat->GetFieldIndex(oFC.bottomfovfield);
        const int iTopFovField = poOgrFeat->GetFieldIndex(oFC.topfovfield);
        const int iNearField = poOgrFeat->GetFieldIndex(oFC.nearfield);

        const char *pszURL = poOgrFeat->GetFieldAsString(iPhotoOverlay);
        const int iImagePyramidTileSize =
            poOgrFeat->GetFieldIndex(oFC.imagepyramid_tilesize_field);
        const int iImagePyramidMaxWidth =
            poOgrFeat->GetFieldIndex(oFC.imagepyramid_maxwidth_field);
        const int iImagePyramidMaxHeight =
            poOgrFeat->GetFieldIndex(oFC.imagepyramid_maxheight_field);
        const int iImagePyramidGridOrigin =
            poOgrFeat->GetFieldIndex(oFC.imagepyramid_gridorigin_field);

        int nTileSize = 0;
        int nMaxWidth = 0;
        int nMaxHeight = 0;
        bool bIsTiledPhotoOverlay = false;
        bool bGridOriginIsUpperLeft = true;
        // OGC KML Abstract Test Case (ATC) 52 and 62
        if (strstr(pszURL, "$[x]") && strstr(pszURL, "$[y]") &&
            strstr(pszURL, "$[level]"))
        {
            bIsTiledPhotoOverlay = true;
            bool bErrorEmitted = false;
            if (iImagePyramidTileSize < 0 ||
                !poOgrFeat->IsFieldSetAndNotNull(iImagePyramidTileSize))
            {
                CPLDebug("LIBKML",
                         "Missing ImagePyramid tileSize. Computing it");
                CPLString osURL = OGRLIBKMLReplaceLevelXYInURL(pszURL, 0, 0, 0);
                if (strstr(osURL, ".kmz/"))
                    osURL = "/vsizip/" + osURL;
                GDALDatasetH hDS = GDALDataset::ToHandle(GDALDataset::Open(
                    osURL, GDAL_OF_RASTER | GDAL_OF_VERBOSE_ERROR));
                if (hDS != nullptr)
                {
                    nTileSize = GDALGetRasterXSize(hDS);
                    if (nTileSize != GDALGetRasterYSize(hDS))
                    {
                        CPLError(CE_Failure, CPLE_AppDefined,
                                 "Non square tile : %dx%d",
                                 GDALGetRasterXSize(hDS),
                                 GDALGetRasterYSize(hDS));
                        nTileSize = 0;
                        bErrorEmitted = true;
                    }
                    GDALClose(hDS);
                }
                else
                {
                    CPLError(CE_Failure, CPLE_AppDefined, "Cannot open %s",
                             osURL.c_str());
                    bErrorEmitted = true;
                }
            }
            else
            {
                nTileSize = poOgrFeat->GetFieldAsInteger(iImagePyramidTileSize);
            }
            if (!bErrorEmitted && (nTileSize <= 1 || !IsPowerOf2(nTileSize)))
            {
                CPLError(CE_Failure, CPLE_AppDefined,
                         "Tile size is not a power of two: %d", nTileSize);
                nTileSize = 0;
            }

            if (nTileSize > 0)
            {
                if (iImagePyramidMaxWidth < 0 ||
                    !poOgrFeat->IsFieldSetAndNotNull(iImagePyramidMaxWidth) ||
                    iImagePyramidMaxHeight < 0 ||
                    !poOgrFeat->IsFieldSetAndNotNull(iImagePyramidMaxHeight))
                {
                    CPLDebug("LIBKML",
                             "Missing ImagePyramid maxWidth and/or maxHeight. "
                             "Computing it");
                    OGRLIBKMLGetMaxDimensions(pszURL, nTileSize, &nMaxWidth,
                                              &nMaxHeight);
                }
                else
                {
                    nMaxWidth =
                        poOgrFeat->GetFieldAsInteger(iImagePyramidMaxWidth);
                    nMaxHeight =
                        poOgrFeat->GetFieldAsInteger(iImagePyramidMaxHeight);
                }

                if (nMaxWidth <= 0 || nMaxHeight <= 0)
                {
                    CPLError(
                        CE_Failure, CPLE_AppDefined,
                        "Cannot generate PhotoOverlay object since there are "
                        "missing information to generate ImagePyramid element");
                }
            }

            if (iImagePyramidGridOrigin >= 0 &&
                poOgrFeat->IsFieldSetAndNotNull(iImagePyramidGridOrigin))
            {
                const char *pszGridOrigin =
                    poOgrFeat->GetFieldAsString(iImagePyramidGridOrigin);
                if (EQUAL(pszGridOrigin, "UpperLeft"))
                {
                    bGridOriginIsUpperLeft = true;
                }
                else if (EQUAL(pszGridOrigin, "BottomLeft"))
                {
                    bGridOriginIsUpperLeft = false;
                }
                else
                {
                    CPLError(
                        CE_Failure, CPLE_AppDefined,
                        "Unhandled value for imagepyramid_gridorigin : %s. "
                        "Assuming UpperLeft",
                        pszGridOrigin);
                }
            }
        }
        else
        {
            if ((iImagePyramidTileSize >= 0 &&
                 poOgrFeat->IsFieldSetAndNotNull(iImagePyramidTileSize)) ||
                (iImagePyramidMaxWidth >= 0 &&
                 poOgrFeat->IsFieldSetAndNotNull(iImagePyramidMaxWidth)) ||
                (iImagePyramidMaxHeight >= 0 &&
                 poOgrFeat->IsFieldSetAndNotNull(iImagePyramidMaxHeight)) ||
                (iImagePyramidGridOrigin >= 0 &&
                 poOgrFeat->IsFieldSetAndNotNull(iImagePyramidGridOrigin)))
            {
                CPLError(
                    CE_Warning, CPLE_AppDefined,
                    "Ignoring any ImagePyramid information since the URL does "
                    "not include $[x] and/or $[y] and/or $[level]");
            }
        }

        // OGC KML Abstract Test Case (ATC) 19 & 35.
        double dfNear = 0.0;

        if ((!bIsTiledPhotoOverlay ||
             (nTileSize > 0 && nMaxWidth > 0 && nMaxHeight > 0)) &&
            iLeftFovField >= 0 &&
            poOgrFeat->IsFieldSetAndNotNull(iLeftFovField) &&
            iRightFovField >= 0 &&
            poOgrFeat->IsFieldSetAndNotNull(iRightFovField) &&
            iBottomFovField >= 0 &&
            poOgrFeat->IsFieldSetAndNotNull(iBottomFovField) &&
            iTopFovField >= 0 &&
            poOgrFeat->IsFieldSetAndNotNull(iTopFovField) && iNearField >= 0 &&
            (dfNear = poOgrFeat->GetFieldAsDouble(iNearField)) > 0)
        {
            const PhotoOverlayPtr poKmlPhotoOverlay =
                kmldom::PhotoOverlay::Make();
            poKmlFeature = poKmlPhotoOverlay;

            const IconPtr poKmlIcon = kmldom::Icon::Make();
            poKmlPhotoOverlay->Consume(poKmlIcon);
            kmldom::HrefPtr href = kmldom::Href::Make();
            href->Consume(kmldom::Field::Create(kmldom::Type_value, pszURL));
            poKmlIcon->Consume(href);

            const ViewVolumePtr poKmlViewVolume =
                kmldom::ViewVolume::Make();
            poKmlPhotoOverlay->Consume(poKmlViewVolume);

            const double dfLeftFov = poOgrFeat->GetFieldAsDouble(iLeftFovField);
            const double dfRightFov =
                poOgrFeat->GetFieldAsDouble(iRightFovField);
            const double dfBottomFov =
                poOgrFeat->GetFieldAsDouble(iBottomFovField);
            const double dfTopFov = poOgrFeat->GetFieldAsDouble(iTopFovField);

            kmldom::LeftFovPtr leftFov = kmldom::LeftFov::Make();
            leftFov->Consume(kmldom::Field::Create(
                kmldom::Type_value, dfLeftFov));
            poKmlViewVolume->Consume(leftFov);

            kmldom::RightFovPtr rightFov = kmldom::RightFov::Make();
            rightFov->Consume(kmldom::Field::Create(
                kmldom::Type_value, dfRightFov));
            poKmlViewVolume->Consume(rightFov);

            kmldom::BottomFovPtr bottomFov = kmldom::BottomFov::Make();
            bottomFov->Consume(kmldom::Field::Create(
                kmldom::Type_value, dfBottomFov));
            poKmlViewVolume->Consume(bottomFov);

            kmldom::TopFovPtr topFov = kmldom::TopFov::Make();
            topFov->Consume(kmldom::Field::Create(
                kmldom::Type_value, dfTopFov));
            poKmlViewVolume->Consume(topFov);

            kmldom::NearPtr nearField = kmldom::Near::Make();
            nearField->Consume(kmldom::Field::Create(
                kmldom::Type_value, dfNear));
            poKmlViewVolume->Consume(nearField);

            if (bIsTiledPhotoOverlay)
            {
                const ImagePyramidPtr poKmlImagePyramid =
                    kmldom::ImagePyramid::Make();
                poKmlPhotoOverlay->Consume(poKmlImagePyramid);

                kmldom::TileSizePtr tileSize = kmldom::TileSize::Make();
                tileSize->Consume(kmldom::Field::Create(
                    kmldom::Type_value, nTileSize));
                poKmlImagePyramid->Consume(tileSize);
                kmldom::MaxWidthPtr maxWidth = kmldom::MaxWidth::Make();
                maxWidth->Consume(kmldom::Field::Create(
                    kmldom::Type_value, nMaxWidth));
                poKmlImagePyramid->Consume(maxWidth);
                kmldom::MaxHeightPtr maxHeight = kmldom::MaxHeight::Make();
                maxHeight->Consume(kmldom::Field::Create(
                    kmldom::Type_value, nMaxHeight));
                poKmlImagePyramid->Consume(maxHeight);
                kmldom::GridOriginPtr gridOrigin = kmldom::GridOrigin::Make();
                gridOrigin->Consume(kmldom::Field::Create(
                    kmldom::Type_value, bGridOriginIsUpperLeft ? 1 : 0));
                poKmlImagePyramid->Consume(gridOrigin);
            }

            const int iPhotoOverlayShapeField =
                poOgrFeat->GetFieldIndex(oFC.photooverlay_shape_field);
            if (iPhotoOverlayShapeField >= 0 &&
                poOgrFeat->IsFieldSetAndNotNull(iPhotoOverlayShapeField))
            {
                const char *pszShape =
                    poOgrFeat->GetFieldAsString(iPhotoOverlayShapeField);
                if (EQUAL(pszShape, "rectangle"))
                    poKmlPhotoOverlay->Consume(kmldom::Field::Create(
                        kmldom::Type_value, kmldom::kmlSHAPE_RECTANGLE));
                else if (EQUAL(pszShape, "cylinder"))
                    poKmlPhotoOverlay->Consume(kmldom::Field::Create(
                        kmldom::Type_value, kmldom::kmlSHAPE_CYLINDER));
                else if (EQUAL(pszShape, "sphere"))
                    poKmlPhotoOverlay->Consume(kmldom::Field::Create(
                        kmldom::Type_value, kmldom::kmlSHAPE_SPHERE));
            }

            elementPtr poKmlElement = geom2kml(poOgrGeom, -1);
            if (!poKmlElement)
                return nullptr;

            poKmlPhotoOverlay->Consume(poKmlElement);
        }
    }

    // NetworkLink.
    if (!poKmlFeature && iNetworkLink >= 0 &&
        poOgrFeat->IsFieldSetAndNotNull(iNetworkLink))
    {
        const NetworkLinkPtr poKmlNetworkLink =
            kmldom::NetworkLink::Make();
        poKmlFeature = poKmlNetworkLink;

        const int iRefreshVisibility =
            poOgrFeat->GetFieldIndex(oFC.networklink_refreshvisibility_field);

        if (iRefreshVisibility >= 0 &&
            poOgrFeat->IsFieldSetAndNotNull(iRefreshVisibility))
        {
            kmldom::RefreshVisibilityPtr refreshVisibility =
                kmldom::RefreshVisibility::Make();
            refreshVisibility->Consume(kmldom::Field::Create(
                kmldom::Type_value,
                iRefreshVisibility));
            poKmlNetworkLink->Consume(refreshVisibility);
        }

        const int iFlyToView =
            poOgrFeat->GetFieldIndex(oFC.networklink_flytoview_field);

        if (iFlyToView >= 0 && poOgrFeat->IsFieldSetAndNotNull(iFlyToView))
        {
            poKmlNetworkLink->Consume(kmldom::FlyToViewPtr(kmldom::FlyToView::Make()));
            poKmlNetworkLink->get_FlyToView()->Consume(kmldom::Field::Create(
                kmldom::Type_value, iFlyToView));
        }

        const LinkPtr poKmlLink = kmldom::Link::Make();
        kmldom::HrefPtr href = kmldom::Href::Make();
        href->Consume(kmldom::Field::Create(
            kmldom::Type_value, iNetworkLink));
        poKmlLink->Consume(href);
        poKmlNetworkLink->Consume(poKmlLink);

        const int iRefreshMode =
            poOgrFeat->GetFieldIndex(oFC.networklink_refreshMode_field);
        const int iRefreshInterval =
            poOgrFeat->GetFieldIndex(oFC.networklink_refreshInterval_field);
        const int iViewRefreshMode =
            poOgrFeat->GetFieldIndex(oFC.networklink_viewRefreshMode_field);
        const int iViewRefreshTime =
            poOgrFeat->GetFieldIndex(oFC.networklink_viewRefreshTime_field);
        const int iViewBoundScale =
            poOgrFeat->GetFieldIndex(oFC.networklink_viewBoundScale_field);
        const int iViewFormat =
            poOgrFeat->GetFieldIndex(oFC.networklink_viewFormat_field);
        const int iHttpQuery =
            poOgrFeat->GetFieldIndex(oFC.networklink_httpQuery_field);

        double dfRefreshInterval = 0.0;
        if (iRefreshInterval >= 0 &&
            poOgrFeat->IsFieldSetAndNotNull(iRefreshInterval))
        {
            dfRefreshInterval = poOgrFeat->GetFieldAsDouble(iRefreshInterval);
            if (dfRefreshInterval < 0)
                dfRefreshInterval = 0.0;
        }

        double dfViewRefreshTime = 0.0;
        if (iViewRefreshTime >= 0 &&
            poOgrFeat->IsFieldSetAndNotNull(iViewRefreshTime))
        {
            dfViewRefreshTime = poOgrFeat->GetFieldAsDouble(iViewRefreshTime);
            if (dfViewRefreshTime < 0)
                dfViewRefreshTime = 0.0;
        }

        kmldom::RefreshModePtr refreshMode = kmldom::RefreshMode::Make();

        if (dfRefreshInterval > 0)  // ATC 51
            refreshMode->Consume(
                kmldom::Field::Create(kmldom::Type_value, "onInterval"));
        else if (iRefreshMode >= 0 &&
                 poOgrFeat->IsFieldSetAndNotNull(iRefreshMode))
        {
            const char *const pszRefreshMode =
                poOgrFeat->GetFieldAsString(iRefreshMode);
            if (EQUAL(pszRefreshMode, "onChange"))
                refreshMode->Consume(
                    kmldom::Field::Create(kmldom::Type_value, "onChange"));
            else if (EQUAL(pszRefreshMode, "onInterval"))
                    refreshMode->Consume(kmldom::Field::Create(
                        kmldom::Type_value, "onInterval"));
            else if (EQUAL(pszRefreshMode, "onExpire"))
                refreshMode->Consume(
                    kmldom::Field::Create(kmldom::Type_value, "onExpire"));
        }

        poKmlLink->Consume(refreshMode);

        if (dfRefreshInterval > 0)  // ATC 9
        {
            kmldom::RefreshIntervalPtr refreshInterval =
                kmldom::RefreshInterval::Make();
            refreshInterval->Consume(kmldom::Field::Create(
                kmldom::Type_value, dfRefreshInterval));
            poKmlLink->Consume(refreshInterval);
        }
            
        kmldom ::ViewRefreshModePtr viewRefreshMode =
            kmldom::ViewRefreshMode::Make();

        if (dfViewRefreshTime > 0)  // ATC 51
            viewRefreshMode->Consume(kmldom::ViewRefreshMode::CreateEnumField(
                kmldom::kmlVIEWREFRESHMODE_ONSTOP));
        else if (iViewRefreshMode >= 0 &&
                 poOgrFeat->IsFieldSetAndNotNull(iViewRefreshMode))
        {
            const char *const pszViewRefreshMode =
                poOgrFeat->GetFieldAsString(iViewRefreshMode);
            if (EQUAL(pszViewRefreshMode, "never"))
                viewRefreshMode->Consume(kmldom::ViewRefreshMode::CreateEnumField(
                    kmldom::kmlVIEWREFRESHMODE_NEVER));
            else if (EQUAL(pszViewRefreshMode, "onRequest"))
                viewRefreshMode->Consume(kmldom::ViewRefreshMode::CreateEnumField(
                    kmldom::kmlVIEWREFRESHMODE_ONREQUEST));
            else if (EQUAL(pszViewRefreshMode, "onStop"))
                viewRefreshMode->Consume(kmldom::ViewRefreshMode::CreateEnumField(
                    kmldom::kmlVIEWREFRESHMODE_ONSTOP));
            else if (EQUAL(pszViewRefreshMode, "onRegion"))
                viewRefreshMode->Consume(kmldom::ViewRefreshMode::CreateEnumField(
                    kmldom::kmlVIEWREFRESHMODE_ONREGION));
        }

        poKmlLink->Consume(viewRefreshMode);
        if (dfViewRefreshTime > 0)  // ATC 9
        {
            kmldom::ViewRefreshTimePtr viewRefreshTime =
                kmldom::ViewRefreshTime::Make();
        viewRefreshTime->Consume(kmldom::Field::Create(
            kmldom::Type_value, dfViewRefreshTime));
        poKmlLink->Consume(viewRefreshTime);
        }
        
        if (iViewBoundScale >= 0 &&
            poOgrFeat->IsFieldSetAndNotNull(iViewBoundScale))
        {
            kmldom::ViewBoundScalePtr viewBoundScale =
                kmldom::ViewBoundScale::Make();
            viewBoundScale->Consume(kmldom::Field::Create(
                kmldom::Type_value,
                iViewBoundScale));

            if (poOgrFeat->GetFieldAsDouble(iViewBoundScale) > 0)  // ATC 9
                poKmlLink->Consume(viewBoundScale);
        }

        if (iViewFormat >= 0 && poOgrFeat->IsFieldSetAndNotNull(iViewFormat))
        {
            kmldom::ViewFormatPtr viewFormat = kmldom::ViewFormat::Make();
            viewFormat->Consume(kmldom::Field::Create(
                kmldom::Type_value, iViewFormat));

            if (poOgrFeat->GetFieldAsString(iViewFormat)[0] != '\0')  // ATC 46
                poKmlLink->Consume(viewFormat);
        }

        if (iHttpQuery >= 0 && poOgrFeat->IsFieldSetAndNotNull(iHttpQuery))
        {
            const char *const pszHttpQuery =
                poOgrFeat->GetFieldAsString(iHttpQuery);
            if (strstr(pszHttpQuery, "[clientVersion]") != nullptr ||
                strstr(pszHttpQuery, "[kmlVersion]") != nullptr ||
                strstr(pszHttpQuery, "[clientName]") != nullptr ||
                strstr(pszHttpQuery, "[language]") != nullptr)  // ATC 47
            {
                kmldom::HttpQueryPtr httpQuery = kmldom::HttpQuery::Make();
                httpQuery->Consume(
                    kmldom::Field::Create(kmldom::Type_value, pszHttpQuery));
                poKmlLink->Consume(httpQuery);
            }
        }

    }

    // Model.
    else if (!poKmlFeature && iModel >= 0 &&
             poOgrFeat->IsFieldSetAndNotNull(iModel) && poOgrGeom != nullptr &&
             !poOgrGeom->IsEmpty() &&
             wkbFlatten(poOgrGeom->getGeometryType()) == wkbPoint)
    {
        const PlacemarkPtr poKmlPlacemark = kmldom::Placemark::Make();
        poKmlFeature = poKmlPlacemark;

        const OGRPoint *const poOgrPoint = poOgrGeom->toPoint();
        ModelPtr model = kmldom::Model::Make();

        LocationPtr location = kmldom::Location::Make();
        model->Consume(location);
        kmldom::LatitudePtr latitude = kmldom::Latitude::Make();
        latitude->Consume(kmldom::Field::Create(
            kmldom::Type_value, poOgrPoint->getY()));
        location->Consume(latitude);
        kmldom::LongitudePtr longitude = kmldom::Longitude::Make();
        longitude->Consume(
            kmldom::Field::Create(kmldom::Type_value, poOgrPoint->getX()));
        location->Consume(longitude);
        if (poOgrPoint->getCoordinateDimension() == 3)
        {
            kmldom::AltitudePtr altitude = kmldom::Altitude::Make();

            location->Consume(altitude);
            altitude->Consume(kmldom::Field::Create(
                kmldom::Type_value, poOgrPoint->getZ()));
        }

        int isGX = FALSE;
        const int iAltitudeMode =
            poOgrFeat->GetFieldIndex(oFC.altitudeModefield);
        if (poOgrFeat->IsFieldSetAndNotNull(iAltitudeMode))
        {
            const int nAltitudeMode = kmlAltitudeModeFromString(
                poOgrFeat->GetFieldAsString(iAltitudeMode), isGX);
            kmldom::AltitudeModePtr altitudeMode = kmldom::AltitudeMode::Make();
            altitudeMode->Consume(kmldom::Field::Create(
                kmldom::Type_value, nAltitudeMode));
            model->Consume(altitudeMode);

            // ATC 55
            if (nAltitudeMode != kmldom::kmlALTITUDEMODE_CLAMPTOGROUND &&
                poOgrPoint->getCoordinateDimension() != 3)
            {
                if (CPLTestBool(
                        CPLGetConfigOption("LIBKML_STRICT_COMPLIANCE", "TRUE")))
                    CPLError(CE_Warning, CPLE_AppDefined,
                             "Altitude should be defined");
            }
        }

        if ((iHeading >= 0 && poOgrFeat->IsFieldSetAndNotNull(iHeading)) ||
            (iTilt >= 0 && poOgrFeat->IsFieldSetAndNotNull(iTilt)) ||
            (iRoll >= 0 && poOgrFeat->IsFieldSetAndNotNull(iRoll)))
        {
            OrientationPtr const orientation = kmldom::Orientation::Make();
            model->Consume(orientation);
            kmldom::HeadingPtr heading = kmldom::Heading::Make();
            if (iHeading >= 0 && poOgrFeat->IsFieldSetAndNotNull(iHeading))
                heading->Consume(kmldom::Field::Create(
                    kmldom::Type_value, iHeading));
            else
                heading->Consume(kmldom::Field::Create(
                    kmldom::Type_value, "0"));
            orientation->Consume(heading);

            kmldom::TiltPtr tilt = kmldom::Tilt::Make();
            if (iTilt >= 0 && poOgrFeat->IsFieldSetAndNotNull(iTilt))
                tilt->Consume(kmldom::Field::Create(
                    kmldom::Type_value, iTilt));
            else
                tilt->Consume(kmldom::Field::Create(
                    kmldom::Type_value, "0"));
            orientation->Consume(tilt);

            kmldom::RollPtr roll = kmldom::Roll::Make();
            if (iRoll >= 0 && poOgrFeat->IsFieldSetAndNotNull(iRoll))
                roll->Consume(kmldom::Field::Create(
                    kmldom::Type_value, iRoll));
            else
                roll->Consume(kmldom::Field::Create(
                    kmldom::Type_value, "0"));
            orientation->Consume(roll);
        }
        const int iScaleX = poOgrFeat->GetFieldIndex(oFC.scalexfield);
        const int iScaleY = poOgrFeat->GetFieldIndex(oFC.scaleyfield);
        const int iScaleZ = poOgrFeat->GetFieldIndex(oFC.scalezfield);

        const kmldom::ModelScalePtr scale = kmldom::ModelScale::Make();
        model->Consume(scale);
        kmldom::XPtr x = kmldom::X::Make();
        if (iScaleX >= 0 && poOgrFeat->IsFieldSetAndNotNull(iScaleX))
            x->Consume(kmldom::Field::Create(
                kmldom::Type_value, iScaleX));
        else
            x->Consume(kmldom::Field::Create(
                kmldom::Type_value, "1"));
        scale->Consume(x);

        kmldom::YPtr y = kmldom::Y::Make();
        if (iScaleY >= 0 && poOgrFeat->IsFieldSetAndNotNull(iScaleY))
            y->Consume(kmldom::Field::Create(
                kmldom::Type_value, iScaleY));
        else
            y->Consume(kmldom::Field::Create(
                kmldom::Type_value, "1"));
        scale->Consume(y);

        kmldom::ZPtr z = kmldom::Z::Make();
        if (iScaleZ >= 0 && poOgrFeat->IsFieldSetAndNotNull(iScaleZ))
            z->Consume(kmldom::Field::Create(
                kmldom::Type_value, iScaleZ));
        else
            z->Consume(kmldom::Field::Create(
                kmldom::Type_value, "1"));
        scale->Consume(z);

        const kmldom::LinkPtr link = kmldom::Link::Make();
        model->Consume(link);
        const char *const pszURL = poOgrFeat->GetFieldAsString(oFC.modelfield);
        kmldom::HrefPtr href = kmldom::Href::Make();
        href->Consume(kmldom::Field::Create(kmldom::Type_value, pszURL));
        link->Consume(href);

        // Collada 3D file?
        if (EQUAL(CPLGetExtensionSafe(pszURL).c_str(), "dae") &&
            CPLTestBool(CPLGetConfigOption("LIBKML_ADD_RESOURCE_MAP", "TRUE")))
        {
            VSILFILE *fp = nullptr;
            bool bIsURL = false;
            if (STARTS_WITH_CI(pszURL, "http://") ||
                STARTS_WITH_CI(pszURL, "https://"))
            {
                bIsURL = true;
                fp = VSIFOpenL(CPLSPrintf("/vsicurl/%s", pszURL), "rb");
            }
            else if (strstr(pszURL, ".kmz/") != nullptr)
            {
                fp = VSIFOpenL(CPLSPrintf("/vsizip/%s", pszURL), "rb");
            }
            else
            {
                fp = VSIFOpenL(pszURL, "rb");
            }
            if (fp != nullptr)
            {
                ResourceMapPtr resourceMap = nullptr;
                const char *pszLine = nullptr;
                while ((pszLine = CPLReadLineL(fp)) != nullptr)
                {
                    const char *pszInitFrom = strstr(pszLine, "<init_from>");
                    if (pszInitFrom)
                    {
                        pszInitFrom += strlen("<init_from>");
                        const char *const pszInitFromEnd =
                            strstr(pszInitFrom, "</init_from>");
                        if (pszInitFromEnd)
                        {
                            CPLString osImage(pszInitFrom);
                            osImage.resize(pszInitFromEnd - pszInitFrom);
                            const std::string osExtension =
                                CPLGetExtensionSafe(osImage);
                            if (EQUAL(osExtension.c_str(), "jpg") ||
                                EQUAL(osExtension.c_str(), "jpeg") ||
                                EQUAL(osExtension.c_str(), "png") ||
                                EQUAL(osExtension.c_str(), "gif"))
                            {
                                if (!resourceMap)
                                    resourceMap =
                                        kmldom::ResourceMap::Make();
                                const AliasPtr alias =
                                    kmldom::Alias::Make();
                                kmldom::TargetHrefPtr targethref =
                                    kmldom::TargetHref::Make();

                                if (bIsURL && CPLIsFilenameRelative(osImage))
                                {
                                    if (STARTS_WITH(pszURL, "http"))
                                        targethref->Consume(kmldom::Field::Create(kmldom::Type_value, CPLSPrintf(
                                            "%s/%s",
                                            CPLGetPathSafe(pszURL).c_str(),
                                            osImage.c_str())));
                                    else
                                        targethref->Consume(kmldom::Field::Create(kmldom::Type_value, CPLFormFilenameSafe(
                                            CPLGetPathSafe(pszURL).c_str(),
                                            osImage, nullptr)));
                                }
                                else
                                    targethref->Consume(kmldom::Field::Create(kmldom::Type_value,
                                                        osImage));

                                alias->Consume(targethref);
                                kmldom::SourceHrefPtr sourcehref =
                                    kmldom::SourceHref::Make();
                                sourcehref->Consume(kmldom::Field::Create(kmldom::Type_value,
                                                    osImage));
                                alias->Consume(sourcehref);
                                resourceMap->Consume(alias);
                            }
                        }
                    }
                }
                if (resourceMap)
                    model->Consume(resourceMap);
                VSIFCloseL(fp);
            }
        }

        poKmlPlacemark->Consume(model);
    }

    // Camera.
    else if (!poKmlFeature && poOgrGeom != nullptr && !poOgrGeom->IsEmpty() &&
             wkbFlatten(poOgrGeom->getGeometryType()) == wkbPoint &&
             poOgrFeat->GetFieldIndex(oFC.camera_longitude_field) < 0 &&
             ((iHeading >= 0 && poOgrFeat->IsFieldSetAndNotNull(iHeading)) ||
              (iTilt >= 0 && poOgrFeat->IsFieldSetAndNotNull(iTilt)) ||
              (iRoll >= 0 && poOgrFeat->IsFieldSetAndNotNull(iRoll))))
    {
        const PlacemarkPtr poKmlPlacemark = kmldom::Placemark::Make();
        poKmlFeature = poKmlPlacemark;

        const OGRPoint *const poOgrPoint = poOgrGeom->toPoint();
        camera = kmldom::Camera::Make();
        kmldom::LatitudePtr latitude = kmldom::Latitude::Make();
        kmldom::LongitudePtr longitude = kmldom::Longitude::Make();
        latitude->Consume(kmldom::Field::Create(
            kmldom::Type_value, poOgrPoint->getY()));
        longitude->Consume(kmldom::Field::Create(
            kmldom::Type_value, poOgrPoint->getX()));
        camera->Consume(latitude);
        camera->Consume(longitude);
        const int iAltitudeMode =
            poOgrFeat->GetFieldIndex(oFC.altitudeModefield);
        if (poOgrFeat->IsFieldSetAndNotNull(iAltitudeMode))
        {
            kmldom::AltitudeModePtr altitudeMode = kmldom::AltitudeMode::Make();
            altitudeMode->Consume(kmldom::Field::Create(
                kmldom::Type_value,
                iAltitudeMode));
            camera->Consume(altitudeMode);
        }
        else if (CPLTestBool(
                     CPLGetConfigOption("LIBKML_STRICT_COMPLIANCE", "TRUE")))
        {
            CPLError(CE_Warning, CPLE_AppDefined,
                     "Camera should define altitudeMode != 'clampToGround'");
        }

        if (poOgrPoint->getCoordinateDimension() == 3)
        {
            kmldom::AltitudePtr altitude = kmldom::Altitude::Make();
            altitude->Consume(kmldom::Field::Create(
                kmldom::Type_value, poOgrPoint->getZ()));
            camera->Consume(altitude);
        }
        else if (CPLTestBool(
                     CPLGetConfigOption("LIBKML_STRICT_COMPLIANCE", "TRUE")))
        {
            CPLError(CE_Warning, CPLE_AppDefined,
                     "Camera should have an altitude/Z");
            kmldom::AltitudePtr altitude = kmldom::Altitude::Make();
            altitude->Consume(kmldom::Field::Create(kmldom::Type_value, "0.0"));
            camera->Consume(altitude);
        }

        if (iHeading >= 0 && poOgrFeat->IsFieldSetAndNotNull(iHeading))
        {
            kmldom::HeadingPtr heading = kmldom::Heading::Make();
            heading->Consume(kmldom::Field::Create(
                kmldom::Type_value, iHeading));
            camera->Consume(heading);
        }
        if (iTilt >= 0 && poOgrFeat->IsFieldSetAndNotNull(iTilt))
        {
            kmldom::TiltPtr tilt = kmldom::Tilt::Make();
            tilt->Consume(kmldom::Field::Create(
                kmldom::Type_value, iTilt));
            camera->Consume(tilt);
        }
        if (iRoll >= 0 && poOgrFeat->IsFieldSetAndNotNull(iRoll))
        {
            kmldom::RollPtr roll = kmldom::Roll::Make();
            roll->Consume(kmldom::Field::Create(
                kmldom::Type_value, iRoll));
            camera->Consume(roll);
        }
        poKmlPlacemark->Consume(camera);
    }
    else if (!poKmlFeature)
    {
        const PlacemarkPtr poKmlPlacemark = kmldom::Placemark::Make();
        poKmlFeature = poKmlPlacemark;

        if (poOgrGeom)
        {
            elementPtr poKmlElement = geom2kml(poOgrGeom, -1);
            if (!poKmlElement)
            {
                CPLError(CE_Failure, CPLE_AppDefined,
                         "Cannot translate feature: %s",
                         poOgrFeat->DumpReadableAsString().c_str());
                return nullptr;
            }

            poKmlPlacemark->Consume(poKmlElement);
        }
    }

    if (!camera)
        camera = feat2kmlcamera(oFC, iHeading, iTilt, iRoll, poOgrFeat);
    if (camera)
        poKmlFeature->Consume(camera);

    /***** style *****/
    featurestyle2kml(poOgrDS, poOgrLayer, poOgrFeat, poKmlFeature);

    /***** fields *****/
    field2kml(poOgrFeat, poOgrLayer, poKmlFeature,
              bUseSimpleField, oFC);

    return poKmlFeature;
}

OGRFeature *
kml2feat(PlacemarkPtr poKmlPlacemark, OGRLIBKMLDataSource *poOgrDS,
         OGRLIBKMLLayer *poOgrLayer, OGRFeatureDefn *poOgrFeatDefn,
         OGRSpatialReference *poOgrSRS,
         const std::map<std::string, int> &mapSimpleFieldNameToOgrFieldIx)
{
    OGRFeature *poOgrFeat = new OGRFeature(poOgrFeatDefn);

    /***** style *****/
    kml2featurestyle(poKmlPlacemark, poOgrDS, poOgrLayer, poOgrFeat);

    /***** geometry *****/
    if (poKmlPlacemark->has_GxMultiTrack())
    {
        OGRGeometry *const poOgrGeom = 
            kml2geom(poKmlPlacemark->get_GxMultiTrack(), poOgrSRS);
        poOgrFeat->SetGeometryDirectly(poOgrGeom);
    }
    else if (poKmlPlacemark->has_GxTrack())
    {
        OGRGeometry *const poOgrGeom = 
            kml2geom(poKmlPlacemark->get_GxTrack(), poOgrSRS);
        poOgrFeat->SetGeometryDirectly(poOgrGeom);
    }
    else if (poKmlPlacemark->has_LinearRing())
    {
        OGRGeometry *const poOgrGeom = 
            kml2geom(poKmlPlacemark->get_LinearRing(), poOgrSRS);
        poOgrFeat->SetGeometryDirectly(poOgrGeom);
    }
    else if (poKmlPlacemark->has_LineString())
    {
        OGRGeometry *const poOgrGeom =
            kml2geom(poKmlPlacemark->get_LineString(), poOgrSRS);
        poOgrFeat->SetGeometryDirectly(poOgrGeom);
    }
    else if (poKmlPlacemark->has_Model())
    {
        OGRGeometry *const poOgrGeom = 
            kml2geom(poKmlPlacemark->get_Model(), poOgrSRS);
        poOgrFeat->SetGeometryDirectly(poOgrGeom);
    }
    else if (poKmlPlacemark->has_MultiGeometry())
    {
        OGRGeometry *const poOgrGeom = 
            kml2geom(poKmlPlacemark->get_MultiGeometry(), poOgrSRS);
        poOgrFeat->SetGeometryDirectly(poOgrGeom);
    }
    else if (poKmlPlacemark->has_Point())
    {
        OGRGeometry *const poOgrGeom = 
            kml2geom(poKmlPlacemark->get_Point(), poOgrSRS);
        poOgrFeat->SetGeometryDirectly(poOgrGeom);
    }
    else if (poKmlPlacemark->has_Polygon())
    {
        OGRGeometry *const poOgrGeom = 
            kml2geom(poKmlPlacemark->get_Polygon(), poOgrSRS);
        poOgrFeat->SetGeometryDirectly(poOgrGeom);
    }
    else if (poKmlPlacemark->has_Camera())
    {
        const CameraPtr camera = poKmlPlacemark->get_Camera();
        if (camera->has_Longitude() && camera->has_Latitude())
        {
            if (camera->has_Altitude())
                poOgrFeat->SetGeometryDirectly(new OGRPoint(
                    std::stod(camera->get_Longitude()->get_value()),
                    std::stod(camera->get_Latitude()->get_value()),
                    std::stod(camera->get_Altitude()->get_value())));
            else
                poOgrFeat->SetGeometryDirectly(new OGRPoint(
                    std::stod(camera->get_Longitude()->get_value()),
                    std::stod(camera->get_Latitude()->get_value())));
            poOgrFeat->GetGeometryRef()->assignSpatialReference(poOgrSRS);
        }
    }

    /***** fields *****/
    kml2field(poOgrFeat, poKmlPlacemark,
              poOgrLayer->GetFieldConfig(), mapSimpleFieldNameToOgrFieldIx);

    return poOgrFeat;
}

OGRFeature *kmlgroundoverlay2feat(
    GroundOverlayPtr poKmlOverlay, OGRLIBKMLDataSource * /* poOgrDS */,
    OGRLIBKMLLayer *poOgrLayer, OGRFeatureDefn *poOgrFeatDefn,
    OGRSpatialReference *poOgrSRS,
    const std::map<std::string, int> &mapSimpleFieldNameToOgrFieldIx)
{
    OGRFeature *poOgrFeat = new OGRFeature(poOgrFeatDefn);

    /***** geometry *****/
    if (poKmlOverlay->has_LatLonBox())
    {
        OGRGeometry *const poOgrGeom =
            kml2geom_latlonbox(poKmlOverlay->get_LatLonBox(), poOgrSRS);
        poOgrFeat->SetGeometryDirectly(poOgrGeom);
    }
    else if (poKmlOverlay->has_GxLatLonQuad())
    {
        OGRGeometry *const poOgrGeom =
            kml2geom_latlonquad(poKmlOverlay->get_GxLatLonQuad(), poOgrSRS);
        poOgrFeat->SetGeometryDirectly(poOgrGeom);
    }

    /***** fields *****/
    kml2field(poOgrFeat, poKmlOverlay, poOgrLayer->GetFieldConfig(),
              mapSimpleFieldNameToOgrFieldIx);

    return poOgrFeat;
}
