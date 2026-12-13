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

#include "ogr_geometry.h"
#include "ogr_p.h"
#include "ogrlibkmlgeometry.h"

using kmldom::CoordinatesPtr;
using kmldom::elementPtr;
using kmldom::GxLatLonQuadPtr;
using kmldom::GxMultiTrackPtr;
using kmldom::GxTrackPtr;
using kmldom::InnerBoundaryIsPtr;
using kmldom::LatLonBoxPtr;
using kmldom::LinearRingPtr;
using kmldom::LineStringPtr;
using kmldom::MultiGeometryPtr;
using kmldom::OuterBoundaryIsPtr;
using kmldom::PointPtr;
using kmldom::PolygonPtr;

/******************************************************************************
 KmlCoordinate

 Convenience class used to access the coordinate values stored in a KML
 <coordinates> element. The class parses a single coordinate tuple in the form

   longitude,latitude[,altitude]

 and provides accessors compatible with the needs of the legacy libkml driver
 code.

******************************************************************************/

class KmlCoordinate
{
  public:
    explicit KmlCoordinate(const std::string &value)
        : altitude_(0.0), has_altitude_(false), latitude_(0.0), longitude_(0.0)
    {
        Parse(value);
    }

    double get_altitude() const
    {
        return altitude_;
    }

    double get_latitude() const
    {
        return latitude_;
    }

    double get_longitude() const
    {
        return longitude_;
    }

    bool has_altitude() const
    {
        return has_altitude_;
    }

  private:
    void Parse(const std::string &value)
    {
        const size_t comma1 = value.find(',');

        if (comma1 == std::string::npos)
            return;

        const size_t comma2 = value.find(',', comma1 + 1);

        longitude_ = CPLAtof(value.substr(0, comma1).c_str());

        if (comma2 == std::string::npos)
        {
            latitude_ = CPLAtof(value.substr(comma1 + 1).c_str());

            return;
        }

        latitude_ =
            CPLAtof(value.substr(comma1 + 1, comma2 - comma1 - 1).c_str());

        altitude_ = CPLAtof(value.substr(comma2 + 1).c_str());

        has_altitude_ = true;
    }

    double altitude_;
    bool has_altitude_;
    double latitude_;
    double longitude_;
};

static bool NormalizeLongLat(double &x, double &y)
{
    if (x >= -180 && x <= 180)
    {
        // nominal
    }
    else if (x > 180 && x <= 180 + 360)
        x -= 360;
    else if (x < -180 && x >= -180 - 360)
        x += 360;
    else
    {
        const bool bStrictCompliance =
            CPLTestBool(CPLGetConfigOption("LIBKML_STRICT_COMPLIANCE", "TRUE"));
        CPLError(bStrictCompliance ? CE_Failure : CE_Warning, CPLE_AppDefined,
                 "Invalid longitude %g", x);
        if (bStrictCompliance)
            return false;
    }

    constexpr double EPSILON = 1e-8;
    if (y >= -90 && y <= 90)
    {
        // nominal
    }
    else if (y > 90 && y < 90 + EPSILON)
    {
        y = 90;
    }
    else if (y < -90 && y > -90 - EPSILON)
    {
        y = -90;
    }
    else
    {
        const bool bStrictCompliance =
            CPLTestBool(CPLGetConfigOption("LIBKML_STRICT_COMPLIANCE", "TRUE"));
        CPLError(bStrictCompliance ? CE_Failure : CE_Warning, CPLE_AppDefined,
                 "Invalid latitude %g", y);
        if (bStrictCompliance)
            return false;
    }
    return true;
}

/******************************************************************************
 Function to write out a ogr geometry to kml.

Args:
          poOgrGeom     the ogr geometry
          extra         used in recursion, just pass -1
          poKmlFactory  pointer to the libkml dom factory

Returns:
          ElementPtr to the geometry created

******************************************************************************/

elementPtr geom2kml(OGRGeometry *poOgrGeom, int extra)
{
    if (!poOgrGeom)
    {
        return nullptr;
    }

    /***** libkml geom vars *****/
    CoordinatesPtr coordinates = nullptr;

    // This will be the return value.
    elementPtr poKmlGeometry = nullptr;

    /***** Other vars *****/
    int numpoints = 0;
    const OGRwkbGeometryType type = poOgrGeom->getGeometryType();

    switch (type)
    {
        case wkbPoint:
        {
            const OGRPoint *poOgrPoint = poOgrGeom->toPoint();
            PointPtr poKmlPoint = nullptr;
            if (poOgrPoint->getCoordinateDimension() == 0)
            {
                poKmlPoint = kmldom::Point::Make();
                poKmlGeometry = poKmlPoint;
            }
            else
            {
                double x = poOgrPoint->getX();
                double y = poOgrPoint->getY();

                if (!NormalizeLongLat(x, y))
                    return nullptr;

                coordinates = kmldom::Coordinates::Make();
                coordinates->Consume(kmldom::Field::Create(
                    kmldom::Type_value,
                    std::to_string(y) + ", " + std::to_string(x)));
                poKmlPoint = kmldom::Point::Make();
                poKmlGeometry = poKmlPoint;
                poKmlPoint->Consume(coordinates);
            }

            break;
        }
        case wkbPoint25D:
        {
            const OGRPoint *poOgrPoint = poOgrGeom->toPoint();

            double x = poOgrPoint->getX();
            double y = poOgrPoint->getY();
            const double z = poOgrPoint->getZ();

            if (!NormalizeLongLat(x, y))
                return nullptr;

            coordinates = kmldom::Coordinates::Make();
            coordinates->Consume(kmldom::Field::Create(
                kmldom::Type_value,
                std::to_string(y) + ", " + std::to_string(x) + ", " + std::to_string(z)));
            PointPtr poKmlPoint = kmldom::Point::Make();
            poKmlGeometry = poKmlPoint;
            poKmlPoint->Consume(coordinates);

            break;
        }
        case wkbLineString:
        {
            OGRLineString *poOgrLineString = poOgrGeom->toLineString();

            if (extra >= 0)
            {
                poOgrGeom->toLinearRing()->closeRings();
            }

            numpoints = poOgrLineString->getNumPoints();
            if (extra >= 0)
            {
                if (numpoints < 4 && CPLTestBool(CPLGetConfigOption(
                                         "LIBKML_STRICT_COMPLIANCE", "TRUE")))
                {
                    CPLError(CE_Failure, CPLE_NotSupported,
                             "A linearring should have at least 4 points");
                    return nullptr;
                }
            }
            else
            {
                if (numpoints < 2 && CPLTestBool(CPLGetConfigOption(
                                         "LIBKML_STRICT_COMPLIANCE", "TRUE")))
                {
                    CPLError(CE_Failure, CPLE_NotSupported,
                             "A linestring should have at least 2 points");
                    return nullptr;
                }
            }

            coordinates = kmldom::Coordinates::Make();

            OGRPoint point;

            for (int i = 0; i < numpoints; i++)
            {
                poOgrLineString->getPoint(i, &point);

                double x = point.getX();
                double y = point.getY();

                if (!NormalizeLongLat(x, y))
                    return nullptr;

                coordinates->Consume(kmldom::Field::Create(
                    kmldom::Type_value,
                    std::to_string(y) + ", " + std::to_string(x)));
            }

            /***** Check if its a wkbLinearRing *****/
            if (extra < 0)
            {
                LineStringPtr poKmlLineString =
                    kmldom::LineString::Make();
                poKmlGeometry = poKmlLineString;
                poKmlLineString->Consume(coordinates);

                break;
            }
            [[fallthrough]];
        }
            /***** fallthrough *****/

        case wkbLinearRing:  // This case is for readability only.
        {
            LinearRingPtr poKmlLinearRing = kmldom::LinearRing::Make();
            poKmlLinearRing->Consume(coordinates);

            if (!extra)
            {
                OuterBoundaryIsPtr poKmlOuterRing =
                    kmldom::OuterBoundaryIs::Make();
                poKmlOuterRing->Consume(poKmlLinearRing);
                poKmlGeometry = poKmlOuterRing;
            }
            else
            {
                InnerBoundaryIsPtr poKmlInnerRing =
                    kmldom::InnerBoundaryIs::Make();
                poKmlGeometry = poKmlInnerRing;
                poKmlInnerRing->Consume(poKmlLinearRing);
            }

            break;
        }
        case wkbLineString25D:
        {
            const OGRLineString *poOgrLineString = poOgrGeom->toLineString();

            if (extra >= 0)
            {
                poOgrGeom->toLinearRing()->closeRings();
            }

            numpoints = poOgrLineString->getNumPoints();
            if (extra >= 0)
            {
                if (numpoints < 4 && CPLTestBool(CPLGetConfigOption(
                                         "LIBKML_STRICT_COMPLIANCE", "TRUE")))
                {
                    CPLError(CE_Failure, CPLE_NotSupported,
                             "A linearring should have at least 4 points");
                    return nullptr;
                }
            }
            else
            {
                if (numpoints < 2 && CPLTestBool(CPLGetConfigOption(
                                         "LIBKML_STRICT_COMPLIANCE", "TRUE")))
                {
                    CPLError(CE_Failure, CPLE_NotSupported,
                             "A linestring should have at least 2 points");
                    return nullptr;
                }
            }

            coordinates = kmldom::Coordinates::Make();
            OGRPoint point;

            for (int i = 0; i < numpoints; i++)
            {
                poOgrLineString->getPoint(i, &point);

                double x = point.getX();
                double y = point.getY();
                const double z = point.getZ();

                if (!NormalizeLongLat(x, y))
                    return nullptr;

                coordinates->Consume(kmldom::Field::Create(
                    kmldom::Type_value, std::to_string(y) + ", " +
                                            std::to_string(x) + ", " +
                                            std::to_string(z)));
            }

            /***** Check if its a wkbLinearRing *****/
            if (extra < 0)
            {
                LineStringPtr poKmlLineString =
                    kmldom::LineString::Make();
                poKmlGeometry = poKmlLineString;
                poKmlLineString->Consume(coordinates);

                break;
            }
            /***** fallthrough *****/

            // case wkbLinearRing25D: // This case is for readability only.

            LinearRingPtr poKmlLinearRing = kmldom::LinearRing::Make();
            poKmlLinearRing->Consume(coordinates);

            if (!extra)
            {
                OuterBoundaryIsPtr poKmlOuterRing =
                    kmldom::OuterBoundaryIs::Make();
                poKmlGeometry = poKmlOuterRing;
                poKmlOuterRing->Consume(poKmlLinearRing);
            }
            else
            {
                InnerBoundaryIsPtr poKmlInnerRing =
                    kmldom::InnerBoundaryIs::Make();
                poKmlGeometry = poKmlInnerRing;
                poKmlInnerRing->Consume(poKmlLinearRing);
            }

            break;
        }
        case wkbPolygon:
        {
            if (CPLTestBool(
                    CPLGetConfigOption("LIBKML_STRICT_COMPLIANCE", "TRUE")) &&
                OGRGeometryFactory::haveGEOS())
            {
                std::string osReason;
                if (!poOgrGeom->IsValid(&osReason))
                {
                    CPLError(
                        CE_Failure, CPLE_NotSupported, "Invalid polygon %s: %s",
                        poOgrGeom->exportToWkt().c_str(), osReason.c_str());
                    return nullptr;
                }
            }

            PolygonPtr poKmlPolygon = kmldom::Polygon::Make();
            poKmlGeometry = poKmlPolygon;

            OGRPolygon *poOgrPolygon = poOgrGeom->toPolygon();
            elementPtr poKmlTmpGeometry =
                geom2kml(poOgrPolygon->getExteriorRing(), 0);
            if (!poKmlTmpGeometry)
                return nullptr;
            poKmlPolygon->Consume(poKmlTmpGeometry);

            const int nGeom = poOgrPolygon->getNumInteriorRings();
            for (int i = 0; i < nGeom; i++)
            {
                poKmlTmpGeometry = geom2kml(poOgrPolygon->getInteriorRing(i),
                                            i + 1);
                if (!poKmlTmpGeometry)
                    return nullptr;
                poKmlPolygon->Consume(poKmlTmpGeometry);
            }

            break;
        }
        case wkbPolygon25D:
        {
            if (CPLTestBool(
                    CPLGetConfigOption("LIBKML_STRICT_COMPLIANCE", "TRUE")) &&
                OGRGeometryFactory::haveGEOS())
            {
                std::string osReason;
                if (!poOgrGeom->IsValid(&osReason))
                {
                    CPLError(
                        CE_Failure, CPLE_NotSupported, "Invalid polygon %s: %s",
                        poOgrGeom->exportToWkt().c_str(), osReason.c_str());
                    return nullptr;
                }
            }

            PolygonPtr poKmlPolygon = kmldom::Polygon::Make();
            poKmlGeometry = poKmlPolygon;

            OGRPolygon *poOgrPolygon = poOgrGeom->toPolygon();
            elementPtr poKmlTmpGeometry =
                geom2kml(poOgrPolygon->getExteriorRing(), 0);
            if (!poKmlTmpGeometry)
                return nullptr;
            poKmlPolygon->Consume(poKmlTmpGeometry);

            const int nGeom = poOgrPolygon->getNumInteriorRings();
            for (int i = 0; i < nGeom; i++)
            {
                poKmlTmpGeometry =
                    geom2kml(poOgrPolygon->getInteriorRing(i), i + 1);
                if (!poKmlTmpGeometry)
                    return nullptr;
                poKmlPolygon->Consume(poKmlTmpGeometry);
            }

            break;
        }
        case wkbMultiPoint:
        case wkbMultiLineString:
        case wkbMultiPolygon:
        case wkbGeometryCollection:
        case wkbMultiPoint25D:
        case wkbMultiLineString25D:
        case wkbMultiPolygon25D:
        case wkbGeometryCollection25D:
        {
            OGRGeometryCollection *poOgrMultiGeom =
                poOgrGeom->toGeometryCollection();

            const int nGeom = poOgrMultiGeom->getNumGeometries();

            if (nGeom == 1 && CPLTestBool(CPLGetConfigOption(
                                  "LIBKML_STRICT_COMPLIANCE", "TRUE")))
            {
                CPLDebug("LIBKML",
                         "Turning multiple geometry into single geometry");
                poKmlGeometry = geom2kml(poOgrMultiGeom->getGeometryRef(0), -1);
                if (!poKmlGeometry)
                    return nullptr;
            }
            else
            {
                if (nGeom == 0 && CPLTestBool(CPLGetConfigOption(
                                      "LIBKML_STRICT_COMPLIANCE", "TRUE")))
                {
                    CPLError(CE_Warning, CPLE_AppDefined,
                             "Empty multi geometry are not recommended");
                }

                MultiGeometryPtr poKmlMultiGeometry =
                    kmldom::MultiGeometry::Make();
                poKmlGeometry = poKmlMultiGeometry;

                for (int i = 0; i < nGeom; i++)
                {
                    elementPtr poKmlTmpGeometry = geom2kml(
                        poOgrMultiGeom->getGeometryRef(i), -1);
                    if (!poKmlTmpGeometry)
                        return nullptr;
                    poKmlMultiGeometry->Consume(poKmlTmpGeometry);
                }
            }

            break;
        }
        case wkbUnknown:
        case wkbNone:
        default:
            break;
    }

    return poKmlGeometry;
}


/******************************************************************************
 Recursive function to read a kml geometry and translate to ogr.

Args:
            poKmlGeometry   pointer to the kml geometry to translate
            poOgrSRS        pointer to the spatial ref to set on the geometry

Returns:
            pointer to the new ogr geometry object

******************************************************************************/

static OGRGeometry *kml2geom_rec(const elementPtr poKmlGeometry,
                                 OGRSpatialReference *poOgrSRS)
{
    /***** ogr geom vars *****/
    OGRPoint *poOgrPoint = nullptr;
    OGRLineString *poOgrLineString = nullptr;
    OGRLinearRing *poOgrLinearRing = nullptr;
    OGRPolygon *poOgrPolygon = nullptr;
    OGRGeometryCollection *poOgrMultiGeometry = nullptr;
    OGRGeometry *poOgrGeometry = nullptr;
    OGRGeometry *poOgrTmpGeometry = nullptr;

    switch (poKmlGeometry->Type())
    {
        case kmldom::Type_Point:
        {
            PointPtr poKmlPoint = std::static_pointer_cast<kmldom::Point>(poKmlGeometry);
            if (poKmlPoint->has_Coordinates())
            {
                CoordinatesPtr poKmlCoordinates = poKmlPoint->get_Coordinates();
                const KmlCoordinate oKmlVec(poKmlCoordinates->get_value());

                if (oKmlVec.has_altitude())
                    poOgrPoint = new OGRPoint(oKmlVec.get_longitude(),
                                                oKmlVec.get_latitude(),
                                                oKmlVec.get_altitude());
                else
                    poOgrPoint = new OGRPoint(oKmlVec.get_longitude(),
                                                oKmlVec.get_latitude());

                poOgrGeometry = poOgrPoint;
            }
            else
            {
                poOgrGeometry = new OGRPoint();
            }

            break;
        }
        case kmldom::Type_LineString:
        {
            LineStringPtr poKmlLineString = std::static_pointer_cast<kmldom::LineString>(poKmlGeometry);
            poOgrLineString = new OGRLineString();
            if (poKmlLineString->has_Coordinates())
            {
                CoordinatesPtr poKmlCoordinates =
                poKmlLineString->get_Coordinates();

                const KmlCoordinate oKmlVec(poKmlCoordinates->get_value());
                if (oKmlVec.has_altitude())
                    poOgrLineString->addPoint(oKmlVec.get_longitude(),
                                                oKmlVec.get_latitude(),
                                                oKmlVec.get_altitude());
                else
                    poOgrLineString->addPoint(oKmlVec.get_longitude(),
                                                oKmlVec.get_latitude());
            }
            poOgrGeometry = poOgrLineString;

            break;
        }
        case kmldom::Type_LinearRing:
        {
            LinearRingPtr poKmlLinearRing = std::static_pointer_cast<kmldom::LinearRing>(poKmlGeometry);
            poOgrLinearRing = new OGRLinearRing();
            if (poKmlLinearRing->has_Coordinates())
            {
                CoordinatesPtr poKmlCoordinates =
                poKmlLinearRing->get_Coordinates();

                const KmlCoordinate oKmlVec(poKmlCoordinates->get_value());
                if (oKmlVec.has_altitude())
                    poOgrLinearRing->addPoint(oKmlVec.get_longitude(),
                                                oKmlVec.get_latitude(),
                                                oKmlVec.get_altitude());
                else
                    poOgrLinearRing->addPoint(oKmlVec.get_longitude(),
                                                oKmlVec.get_latitude());
            }
            poOgrGeometry = poOgrLinearRing;

            break;
        }
        case kmldom::Type_Polygon:
        {
            PolygonPtr poKmlPolygon = std::static_pointer_cast<kmldom::Polygon>(poKmlGeometry);

            poOgrPolygon = new OGRPolygon();
            if (poKmlPolygon->has_OuterBoundaryIs())
            {
                OuterBoundaryIsPtr poKmlOuterRing =
                    poKmlPolygon->get_OuterBoundaryIs();
                LinearRingPtr poKmlLinearRing =
                    poKmlOuterRing->get_LinearRing();
                if (poKmlLinearRing)
                {
                    poOgrTmpGeometry = kml2geom_rec(poKmlLinearRing, poOgrSRS);

                    poOgrPolygon->addRingDirectly(
                        poOgrTmpGeometry->toLinearRing());
                }
            }
            const size_t nRings =
                poKmlPolygon->get_InnerBoundaryIs_array_size();
            for (size_t i = 0; i < nRings; i++)
            {
                InnerBoundaryIsPtr poKmlInnerRing =
                    poKmlPolygon->get_InnerBoundaryIs_array_at(i);
                LinearRingPtr poKmlLinearRing =
                    poKmlInnerRing->get_LinearRing();
                if (poKmlLinearRing)
                {
                    poOgrTmpGeometry = kml2geom_rec(poKmlLinearRing, poOgrSRS);

                    poOgrPolygon->addRingDirectly(
                        poOgrTmpGeometry->toLinearRing());
                }
            }
            poOgrGeometry = poOgrPolygon;

            break;
        }
        case kmldom::Type_MultiGeometry:
        {
            MultiGeometryPtr poKmlMultiGeometry =
                std::static_pointer_cast<kmldom::MultiGeometry>(poKmlGeometry);
            const size_t nGeom = poKmlMultiGeometry->get_Geometry_array_size();

            // Detect subgeometry type to instantiate appropriate
            // multi geometry type.
            kmldom::KmlDomType type;
            for (size_t i = 0; i < nGeom; i++)
            {
                elementPtr poKmlTmpGeometry =
                    poKmlMultiGeometry->get_Geometry_array_at(i);
                type = poKmlTmpGeometry->Type();
            }

            if (type == kmldom::Type_Point)
                poOgrMultiGeometry = new OGRMultiPoint();
            else if (type == kmldom::Type_LineString)
                poOgrMultiGeometry = new OGRMultiLineString();
            else if (type == kmldom::Type_Polygon)
                poOgrMultiGeometry = new OGRMultiPolygon();
            else
                poOgrMultiGeometry = new OGRGeometryCollection();

            for (size_t i = 0; i < nGeom; i++)
            {
                elementPtr poKmlTmpGeometry =
                    poKmlMultiGeometry->get_Geometry_array_at(i);
                poOgrTmpGeometry = kml2geom_rec(poKmlTmpGeometry, poOgrSRS);

                poOgrMultiGeometry->addGeometryDirectly(poOgrTmpGeometry);
            }
            poOgrGeometry = poOgrMultiGeometry;
            break;
        }
        case kmldom::Type_GxTrack:
        {
            GxTrackPtr poKmlGxTrack = std::static_pointer_cast<kmldom::GxTrack>(poKmlGeometry);
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wnull-dereference"
#endif
            const size_t nCoords = poKmlGxTrack->get_GxCoord_array_size();
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
            poOgrLineString = new OGRLineString();
            for (size_t i = 0; i < nCoords; i++)
            {
                const KmlCoordinate oKmlVec(poKmlGxTrack->get_GxCoord_array_at(i)->get_value());
                if (oKmlVec.has_altitude())
                    poOgrLineString->addPoint(oKmlVec.get_longitude(),
                                              oKmlVec.get_latitude(),
                                              oKmlVec.get_altitude());
                else
                    poOgrLineString->addPoint(oKmlVec.get_longitude(),
                                              oKmlVec.get_latitude());
            }
            poOgrGeometry = poOgrLineString;
            break;
        }
        case kmldom::Type_GxMultiTrack:
        {
            GxMultiTrackPtr poKmlGxMultiTrack =
                std::static_pointer_cast<kmldom::GxMultiTrack>(poKmlGeometry);
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wnull-dereference"
#endif
            const size_t nGeom = poKmlGxMultiTrack->get_GxTrack_array_size();
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
            poOgrMultiGeometry = new OGRMultiLineString();
            for (size_t j = 0; j < nGeom; j++)
            {
                GxTrackPtr poKmlGxTrack =
                    poKmlGxMultiTrack->get_GxTrack_array_at(j);
                const size_t nCoords = poKmlGxTrack->get_GxCoord_array_size();
                poOgrLineString = new OGRLineString();
                for (size_t i = 0; i < nCoords; i++)
                {
                    const KmlCoordinate oKmlVec(poKmlGxTrack->get_GxCoord_array_at(i)->get_value());
                    if (oKmlVec.has_altitude())
                        poOgrLineString->addPoint(oKmlVec.get_longitude(),
                                                  oKmlVec.get_latitude(),
                                                  oKmlVec.get_altitude());
                    else
                        poOgrLineString->addPoint(oKmlVec.get_longitude(),
                                                  oKmlVec.get_latitude());
                }
                poOgrMultiGeometry->addGeometryDirectly(poOgrLineString);
            }
            poOgrGeometry = poOgrMultiGeometry;
            break;
        }

        default:
        {
            break;
        }
    }

    if (poOgrGeometry)
        poOgrGeometry->assignSpatialReference(poOgrSRS);

    return poOgrGeometry;
}

static OGRGeometry *kml2geom_latlonbox_int(const LatLonBoxPtr &poKmlLatLonBox,
                                           OGRSpatialReference *poOgrSRS)
{
    if (!poKmlLatLonBox->has_North() || !poKmlLatLonBox->has_South() ||
        !poKmlLatLonBox->has_East() || !poKmlLatLonBox->has_West())
    {
        return nullptr;
    }
    const double north = std::stod(poKmlLatLonBox->get_North()->get_value());
    const double south = std::stod(poKmlLatLonBox->get_South()->get_value());
    const double east = std::stod(poKmlLatLonBox->get_East()->get_value());
    const double west = std::stod(poKmlLatLonBox->get_West()->get_value());

    OGRLinearRing *poOgrRing = new OGRLinearRing();
    poOgrRing->addPoint(east, north, 0.0);
    poOgrRing->addPoint(east, south, 0.0);
    poOgrRing->addPoint(west, south, 0.0);
    poOgrRing->addPoint(west, north, 0.0);
    poOgrRing->addPoint(east, north, 0.0);

    OGRPolygon *poOgrPolygon = new OGRPolygon();
    poOgrPolygon->addRingDirectly(poOgrRing);
    poOgrPolygon->assignSpatialReference(poOgrSRS);

    return poOgrPolygon;
}

static OGRGeometry *
kml2geom_latlonquad_int(const GxLatLonQuadPtr &poKmlLatLonQuad,
                        OGRSpatialReference *poOgrSRS)
{
    if (!poKmlLatLonQuad->has_Coordinates())
        return nullptr;

    const CoordinatesPtr &poKmlCoordinates = poKmlLatLonQuad->get_Coordinates();

    OGRLinearRing *poOgrLinearRing = new OGRLinearRing();

    KmlCoordinate oKmlVec(poKmlCoordinates->get_value());
    if (oKmlVec.has_altitude())
        poOgrLinearRing->addPoint(oKmlVec.get_longitude(),
                                    oKmlVec.get_latitude(),
                                    oKmlVec.get_altitude());
    else
        poOgrLinearRing->addPoint(oKmlVec.get_longitude(),
                                    oKmlVec.get_latitude());

    poOgrLinearRing->closeRings();

    OGRPolygon *poOgrPolygon = new OGRPolygon();
    poOgrPolygon->addRingDirectly(poOgrLinearRing);
    poOgrPolygon->assignSpatialReference(poOgrSRS);

    return poOgrPolygon;
}

/******************************************************************************
 Main function to read a kml geometry and translate to ogr.

Args:
            poKmlGeometry   pointer to the kml geometry to translate
            poOgrSRS        pointer to the spatial ref to set on the geometry

Returns:
            pointer to the new ogr geometry object

******************************************************************************/

OGRGeometry *kml2geom(elementPtr poKmlGeometry, OGRSpatialReference *poOgrSRS)
{
    /***** Get the geometry *****/
    OGRGeometry *poOgrGeometry =
        kml2geom_rec(std::move(poKmlGeometry), poOgrSRS);

    /***** Split the geometry at the dateline? *****/
    const char *pszWrap = CPLGetConfigOption("LIBKML_WRAPDATELINE", "no");
    if (!CPLTestBool(pszWrap))
        return poOgrGeometry;

    char **papszTransformOptions = CSLAddString(nullptr, "WRAPDATELINE=YES");

    /***** Transform *****/
    OGRGeometry *poOgrDstGeometry = OGRGeometryFactory::transformWithOptions(
        poOgrGeometry, nullptr, papszTransformOptions);

    /***** Replace the original geom *****/
    if (poOgrDstGeometry)
    {
        delete poOgrGeometry;
        poOgrGeometry = poOgrDstGeometry;
    }

    CSLDestroy(papszTransformOptions);

    return poOgrGeometry;
}

OGRGeometry *kml2geom_latlonbox(LatLonBoxPtr poKmlLatLonBox,
                                OGRSpatialReference *poOgrSRS)
{
    /***** Get the geometry *****/
    OGRGeometry *poOgrGeometry =
        kml2geom_latlonbox_int(poKmlLatLonBox, poOgrSRS);

    /***** Split the geometry at the dateline? *****/
    const char *pszWrap = CPLGetConfigOption("LIBKML_WRAPDATELINE", "no");

    if (!CPLTestBool(pszWrap))
        return poOgrGeometry;

    char **papszTransformOptions = CSLAddString(nullptr, "WRAPDATELINE=YES");

    /***** Transform *****/
    OGRGeometry *poOgrDstGeometry = OGRGeometryFactory::transformWithOptions(
        poOgrGeometry, nullptr, papszTransformOptions);

    /***** Replace the original geom *****/
    if (poOgrDstGeometry)
    {
        delete poOgrGeometry;
        poOgrGeometry = poOgrDstGeometry;
    }

    CSLDestroy(papszTransformOptions);

    return poOgrGeometry;
}

OGRGeometry *kml2geom_latlonquad(GxLatLonQuadPtr poKmlLatLonQuad,
                                 OGRSpatialReference *poOgrSRS)
{
    /***** Get the geometry *****/
    OGRGeometry *poOgrGeometry =
        kml2geom_latlonquad_int(poKmlLatLonQuad, poOgrSRS);

    /***** Split the geometry at the dateline? *****/
    const char *pszWrap = CPLGetConfigOption("LIBKML_WRAPDATELINE", "no");
    if (!CPLTestBool(pszWrap))
        return poOgrGeometry;

    char **papszTransformOptions = CSLAddString(nullptr, "WRAPDATELINE=YES");

    /***** Transform *****/
    OGRGeometry *poOgrDstGeometry = OGRGeometryFactory::transformWithOptions(
        poOgrGeometry, nullptr, papszTransformOptions);

    /***** Replace the original geom *****/
    if (poOgrDstGeometry)
    {
        delete poOgrGeometry;
        poOgrGeometry = poOgrDstGeometry;
    }

    CSLDestroy(papszTransformOptions);

    return poOgrGeometry;
}
