/******************************************************************************
 *
 * Project:  KML Translator
 * Purpose:  Implements OGRLIBKMLDriver
 * Author:   Brian Case, rush at winkey dot org
 *
 ******************************************************************************
 * Copyright (c) 2010, Brian Case
 *
 * SPDX-License-Identifier: MIT
 *****************************************************************************/

#ifndef OGR_LIBKML_STYLE_H
#define OGR_LIBKML_STYLE_H

#include <string>

kmldom::StylePtr addstylestring2kml(const char *stylestring,
                                    kmldom::StylePtr poKmlStyle,
                                    kmldom::elementPtr poKmlFeature);

/******************************************************************************
 kml2stylemgr
******************************************************************************/

void kml2stylestring(kmldom::StylePtr poKmlStyle, OGRStyleMgr *poOgrSM);

/******************************************************************************
 Functions to follow the kml stylemap if one exists.
******************************************************************************/

kmldom::elementPtr
StyleFromStyleSelector(const kmldom::elementPtr &styleselector,
                       OGRStyleTable *poStyleTable);

kmldom::elementPtr StyleFromStyleURL(const std::string &styleurl,
                                           OGRStyleTable *poStyleTable);

kmldom::elementPtr StyleFromStyleMap(const kmldom::StyleMapPtr &stylemap,
                                           OGRStyleTable *poStyleTable);

/******************************************************************************
 Function to parse a style table out of a document.
******************************************************************************/

void ParseStyles(kmldom::DocumentPtr poKmlDocument,
                 OGRStyleTable **poStyleTable);

/******************************************************************************
 function to add a style table to a kml container
******************************************************************************/

void styletable2kml(OGRStyleTable *poOgrStyleTable,
                    kmldom::elementPtr poKmlContainer,
                    CSLConstList papszOptions = nullptr);

/******************************************************************************
 Function to add a ListStyle and select it to a container.
******************************************************************************/

void createkmlliststyle(const char *pszBaseName,
                        kmldom::elementPtr poKmlLayerContainer,
                        kmldom::DocumentPtr poKmlDocument,
                        const CPLString &osListStyleType,
                        const CPLString &osListStyleIconHref);

#endif  // OGR_LIBKML_STYLE_H
